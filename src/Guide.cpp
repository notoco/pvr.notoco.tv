#include "Guide.h"

#include "Utils.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <malloc.h>
#include <utime.h>

#include <kodi/Filesystem.h>
#include <kodi/General.h>
#include <kodi/c-api/addon-instance/pvr/pvr_epg.h>
#include <pugixml.hpp>
#include <zlib.h>

namespace notoco
{

namespace
{
const char* const CACHE_FOLDER = "special://profile/addon_data/pvr.notoco.tv/";
const char* const OLD_CACHE_FILE = "special://profile/addon_data/pvr.notoco.tv/guide.xml"; // 1.1.4 and older
constexpr size_t FEED_BYTES = 1024 * 1024; // unpacked bytes scanned at a time
constexpr size_t COMPACT_BYTES = 4 * 1024 * 1024;

// the cached download of a guide address (another address does not reuse it)
std::string CacheFile(const std::string& url)
{
  uint32_t hash = 2166136261u;
  for (const char character : url)
  {
    hash ^= static_cast<unsigned char>(character);
    hash *= 16777619u;
  }
  char name[32];
  std::snprintf(name, sizeof(name), "guide-%08x.cache", hash);
  return std::string(CACHE_FOLDER) + name;
}

// the list's copy of a guide copy: only the elements of the list's channels, every day and detail
std::string CompactFile(const std::string& cache)
{
  return cache.substr(0, cache.rfind('.')) + ".small";
}

// what a list's copy was made from: the guide copy (size, time) and the channels' guide names
std::string CompactKey(const kodi::vfs::FileStatus& status, const std::vector<Channel>& channels)
{
  uint32_t hash = 2166136261u;
  for (const Channel& channel : channels)
  {
    for (const std::string* text : {&channel.tvgId, &channel.tvgName, &channel.name})
    {
      for (const char character : *text + '\n')
      {
        hash ^= static_cast<unsigned char>(character);
        hash *= 16777619u;
      }
    }
  }
  char key[80];
  std::snprintf(key, sizeof(key), "<!--notoco 1 %lld %lld %08x-->\n", static_cast<long long>(status.GetSize()),
                static_cast<long long>(status.GetModificationTime()), hash);
  return key;
}

// gzip packed as the text comes (a fast level: the copy is small and written twice a day)
class GzipWriter
{
public:
  GzipWriter() { m_ok = deflateInit2(&m_stream, 1, Z_DEFLATED, 16 + MAX_WBITS, 8, Z_DEFAULT_STRATEGY) == Z_OK; }
  ~GzipWriter()
  {
    if (m_ok)
      deflateEnd(&m_stream);
  }
  GzipWriter(const GzipWriter&) = delete;
  GzipWriter& operator=(const GzipWriter&) = delete;

  void Write(const char* text, size_t length) { Deflate(text, length, Z_NO_FLUSH); }
  void Write(const std::string& text) { Write(text.data(), text.size()); }
  // the packed bytes; false when packing failed
  bool Finish(std::vector<unsigned char>& packed)
  {
    Deflate(nullptr, 0, Z_FINISH);
    packed.swap(m_packed);
    return m_ok;
  }

private:
  void Deflate(const char* text, size_t length, int flush)
  {
    if (!m_ok)
      return;
    m_stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(text));
    m_stream.avail_in = static_cast<uInt>(length);
    unsigned char chunk[16384];
    do
    {
      m_stream.next_out = chunk;
      m_stream.avail_out = sizeof(chunk);
      if (deflate(&m_stream, flush) == Z_STREAM_ERROR)
      {
        m_ok = false;
        return;
      }
      m_packed.insert(m_packed.end(), chunk, chunk + sizeof(chunk) - m_stream.avail_out);
    } while (m_stream.avail_out == 0);
  }

  z_stream m_stream{};
  bool m_ok = false;
  std::vector<unsigned char> m_packed;
};

// the first bytes of a gzip file unpacked (the key line of a list's copy)
std::string LeadingText(const std::vector<unsigned char>& data, size_t length)
{
  std::string text(length, '\0');
  z_stream stream{};
  if (inflateInit2(&stream, 16 + MAX_WBITS) != Z_OK)
    return {};
  stream.next_in = const_cast<unsigned char*>(data.data());
  stream.avail_in = static_cast<uInt>(data.size());
  stream.next_out = reinterpret_cast<Bytef*>(&text[0]);
  stream.avail_out = static_cast<uInt>(length);
  inflate(&stream, Z_NO_FLUSH);
  text.resize(length - stream.avail_out);
  inflateEnd(&stream);
  return text;
}

// XMLTV time: 20261127180000 +0100
// the build's date: a clock earlier than this is wrong
time_t BuildTime()
{
  static const char* const months = "JanFebMarAprMayJunJulAugSepOctNovDec";
  char month[4] = {};
  std::tm parts{};
  if (std::sscanf(__DATE__, "%3s %d %d", month, &parts.tm_mday, &parts.tm_year) != 3)
    return 0;
  const char* found = std::strstr(months, month);
  if (!found)
    return 0;
  parts.tm_mon = static_cast<int>((found - months) / 3);
  parts.tm_year -= 1900;
  return timegm(&parts);
}

// the programmes of a channel starting inside [from, to) the same in both (0: no limit)
bool SameInRange(const std::vector<Programme>& left, const std::vector<Programme>& right, time_t from, time_t to)
{
  const auto inside = [from, to](const Programme& programme)
  { return (!from || programme.start >= from) && (!to || programme.start < to); };
  auto leftEntry = left.begin();
  auto rightEntry = right.begin();
  while (true)
  {
    while (leftEntry != left.end() && !inside(*leftEntry))
      ++leftEntry;
    while (rightEntry != right.end() && !inside(*rightEntry))
      ++rightEntry;
    if (leftEntry == left.end() || rightEntry == right.end())
      return leftEntry == left.end() && rightEntry == right.end();
    if (!(*leftEntry == *rightEntry))
      return false;
    ++leftEntry;
    ++rightEntry;
  }
}

constexpr size_t MAX_ACTORS = 8; // the guide's cast lists up to 40 roles, the info shows a few

// <episode-num system="onscreen">: "S6E68", "S1 E4", "S1E2/3", "E991", "S1", "3", "S3E10-ost." (ost.: the last one)
void ParseEpisode(const char* text, int& season, int& episode, bool& finale)
{
  const char* cursor = text;
  while (*cursor == ' ')
    ++cursor;
  if (*cursor == 'S' || *cursor == 's')
  {
    season = std::atoi(++cursor);
    while (std::isdigit(static_cast<unsigned char>(*cursor)) || *cursor == ' ')
      ++cursor;
  }
  if (*cursor == 'E' || *cursor == 'e')
    ++cursor;
  if (std::isdigit(static_cast<unsigned char>(*cursor)))
    episode = std::atoi(cursor);
  finale = std::strstr(text, "ost.") != nullptr;
}

// the names of <actor>/<director>: "Frank Moses - Bruce Willis" (role - actor) keeps the actor
std::string Credits(const pugi::xml_node& credits, const char* role, size_t limit)
{
  std::string names;
  size_t count = 0;
  for (const pugi::xml_node person : credits.children(role))
  {
    std::string name = person.text().as_string();
    const size_t dash = name.rfind(" - ");
    if (dash != std::string::npos)
      name.erase(0, dash + 3);
    if (name.empty())
      continue;
    if (!names.empty())
      names += EPG_STRING_TOKEN_SEPARATOR;
    names += name;
    if (++count == limit)
      break;
  }
  return names;
}

time_t ParseTime(const char* text)
{
  std::tm parts{};
  char sign = '+';
  int zoneHours = 0;
  int zoneMinutes = 0;
  const int read = std::sscanf(text, "%4d%2d%2d%2d%2d%2d %c%2d%2d", &parts.tm_year, &parts.tm_mon, &parts.tm_mday,
                               &parts.tm_hour, &parts.tm_min, &parts.tm_sec, &sign, &zoneHours, &zoneMinutes);
  if (read < 6)
    return 0;
  parts.tm_year -= 1900;
  parts.tm_mon -= 1;
  time_t time = timegm(&parts);
  if (read == 9)
    time -= (sign == '-' ? -1 : 1) * (zoneHours * 3600 + zoneMinutes * 60);
  return time;
}

std::string Normalized(const std::string& name)
{
  std::string result;
  for (const char character : name)
  {
    if (!std::isspace(static_cast<unsigned char>(character)))
      result += static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
  }
  return result;
}

// The XMLTV elements under <tv> (<channel> first, then <programme>) taken one by one from the
// unpacked text; a programme of a channel not on the list is skipped before it is parsed.
class XmltvScanner
{
public:
  // from, to: the programmes Kodi shows (0: no limit); details: Guide::Details
  XmltvScanner(const std::vector<Channel>& channels, time_t from, time_t to, int details = 0)
      : m_from(from), m_to(to), m_details(details)
  {
    for (const Channel& channel : channels)
    {
      if (!channel.tvgId.empty())
        m_byId[channel.tvgId] = channel.uid;
      m_byName[Normalized(channel.tvgName.empty() ? channel.name : channel.tvgName)] = channel.uid;
      m_byName.emplace(Normalized(channel.name), channel.uid);
    }
  }

  // more unpacked text: the complete elements in it are handled
  void Feed(const char* text, size_t length)
  {
    m_text.append(text, length);
    Scan();
    if (m_offset > COMPACT_BYTES)
    {
      m_text.erase(0, m_offset);
      m_offset = 0;
    }
  }

  std::map<int, std::vector<Programme>>& Programmes() { return m_programmes; }

  // the elements of the list's channels are also written there (every day and detail)
  void CopyTo(GzipWriter* copy) { m_copy = copy; }

private:
  void Scan()
  {
    while (true)
    {
      const size_t open = m_text.find('<', m_offset);
      if (open == std::string::npos)
      {
        m_offset = m_text.size();
        return;
      }
      const bool programme = IsTag(open, "programme");
      if (!programme && !IsTag(open, "channel"))
      {
        m_offset = open + 1; // <?xml ...>, <tv>, </tv>, a comment
        continue;
      }
      const size_t tagEnd = m_text.find('>', open);
      if (tagEnd == std::string::npos)
        return; // the rest comes with the next piece
      size_t end = tagEnd + 1;
      if (m_text[tagEnd - 1] != '/')
      {
        const std::string closing = programme ? "</programme>" : "</channel>";
        const size_t close = m_text.find(closing, tagEnd);
        if (close == std::string::npos)
          return;
        end = close + closing.size();
      }
      if (programme)
        AddProgramme(open, tagEnd, end);
      else
        AddChannel(open, end);
      m_offset = end;
    }
  }

  bool IsTag(size_t open, const char* name) const
  {
    const size_t length = std::strlen(name);
    if (m_text.compare(open + 1, length, name) != 0 || open + 1 + length >= m_text.size())
      return false;
    const char next = m_text[open + 1 + length];
    return next == ' ' || next == '>' || next == '/' || next == '\t' || next == '\n' || next == '\r';
  }

  bool Parse(size_t begin, size_t end)
  {
    return static_cast<bool>(m_document.load_buffer(m_text.data() + begin, end - begin));
  }

  void AddChannel(size_t begin, size_t end)
  {
    if (!Parse(begin, end))
      return;
    const pugi::xml_node node = m_document.child("channel");
    const std::string id = node.attribute("id").as_string();
    auto found = m_byId.find(id);
    if (found == m_byId.end())
    {
      for (const pugi::xml_node name : node.children("display-name"))
      {
        found = m_byName.find(Normalized(name.text().as_string()));
        if (found != m_byName.end())
          break;
      }
      if (found == m_byName.end())
        return;
    }
    m_guideChannels[id] = found->second;
    Copy(begin, end);
  }

  void Copy(size_t begin, size_t end)
  {
    if (!m_copy)
      return;
    m_copy->Write(m_text.data() + begin, end - begin);
    m_copy->Write("\n", 1);
  }

  // an attribute's value from the start tag, as written (empty when missing)
  std::string RawAttribute(const char* name, size_t begin, size_t tagEnd) const
  {
    const size_t nameLength = std::strlen(name);
    size_t attribute = begin;
    while ((attribute = m_text.find(name, attribute)) != std::string::npos && attribute + nameLength + 1 < tagEnd)
    {
      // the whole name: " start=" and not "xstart="
      if (m_text[attribute - 1] == ' ' && m_text[attribute + nameLength] == '=')
      {
        const char quote = m_text[attribute + nameLength + 1];
        const size_t valueEnd = m_text.find(quote, attribute + nameLength + 2);
        if (valueEnd == std::string::npos || valueEnd > tagEnd)
          return {};
        return m_text.substr(attribute + nameLength + 2, valueEnd - attribute - nameLength - 2);
      }
      attribute += nameLength;
    }
    return {};
  }

  void AddProgramme(size_t begin, size_t tagEnd, size_t end)
  {
    // channel="..." read from the start tag: most programmes are not on the list
    const std::string raw = RawAttribute("channel", begin, tagEnd);
    if (raw.empty())
      return;
    // an id with an XML entity (&amp;) is compared after parsing
    if (raw.find('&') == std::string::npos
            ? !m_guideChannels.count(raw)
            : !Parse(begin, end) ||
                  !m_guideChannels.count(m_document.child("programme").attribute("channel").as_string()))
      return;
    Copy(begin, end);
    // outside the days Kodi shows: not parsed, not kept
    if (m_from && ParseTime(RawAttribute("stop", begin, tagEnd).c_str()) <= m_from)
      return;
    if (m_to && ParseTime(RawAttribute("start", begin, tagEnd).c_str()) >= m_to)
      return;
    if (!Parse(begin, end))
      return;
    const pugi::xml_node node = m_document.child("programme");
    const auto channel = m_guideChannels.find(node.attribute("channel").as_string());
    if (channel == m_guideChannels.end())
      return;
    Programme programme;
    programme.start = ParseTime(node.attribute("start").as_string());
    programme.end = ParseTime(node.attribute("stop").as_string());
    programme.title = node.child("title").text().as_string();
    programme.episodeName = node.child("sub-title").text().as_string();
    programme.genre = node.child("category").text().as_string();
    programme.genreType = GenreType(programme.genre);
    if (const pugi::xml_node number = node.find_child_by_attribute("episode-num", "system", "onscreen"))
      ParseEpisode(number.text().as_string(), programme.season, programme.episode, programme.finale);
    if (m_details == 2) // titles only: no descriptions, pictures or details
    {
      if (programme.start > 0 && programme.end > programme.start)
        m_programmes[channel->second].push_back(std::move(programme));
      return;
    }
    programme.plot = node.child("desc").text().as_string();
    programme.icon = node.child("icon").attribute("src").as_string();
    // details for Kodi's programme information: <date>2010</date>, <rating><value>12+</value>,
    // <star-rating><value>6/10</value>, <credits>
    programme.year = std::atoi(node.child("date").text().as_string());
    if (programme.year < 1900)
      programme.year = 0;
    programme.parentalRating = std::atoi(node.child("rating").child("value").text().as_string());
    int stars = 0;
    int scale = 0;
    if (std::sscanf(node.child("star-rating").child("value").text().as_string(), "%d/%d", &stars, &scale) == 2 &&
        scale > 0)
      programme.starRating = std::clamp(stars * 10 / scale, 0, 10);
    if (m_details == 0) // the cast takes the most memory of the details
    {
      const pugi::xml_node credits = node.child("credits");
      programme.cast = Credits(credits, "actor", MAX_ACTORS);
      programme.director = Credits(credits, "director", 2);
    }
    if (programme.start > 0 && programme.end > programme.start)
      m_programmes[channel->second].push_back(std::move(programme));
  }

  std::map<std::string, int> m_byId;
  std::map<std::string, int> m_byName;
  std::map<std::string, int> m_guideChannels; // XMLTV channel id -> channel uid
  std::map<int, std::vector<Programme>> m_programmes;
  time_t m_from;
  time_t m_to;
  int m_details;
  GzipWriter* m_copy = nullptr;
  pugi::xml_document m_document;
  std::string m_text;
  size_t m_offset = 0;
};

// the guide file (gzip or plain XML) through the scanner; false when it is broken
bool Scan(const std::vector<unsigned char>& data, XmltvScanner& scanner)
{
  if (data.size() < 2 || data[0] != 0x1F || data[1] != 0x8B)
  {
    for (size_t offset = 0; offset < data.size(); offset += FEED_BYTES)
      scanner.Feed(reinterpret_cast<const char*>(data.data()) + offset, std::min(FEED_BYTES, data.size() - offset));
    return !data.empty();
  }
  z_stream stream{};
  if (inflateInit2(&stream, 16 + MAX_WBITS) != Z_OK)
    return false;
  stream.next_in = const_cast<unsigned char*>(data.data());
  stream.avail_in = static_cast<uInt>(data.size());
  std::vector<char> chunk(FEED_BYTES);
  int result = Z_OK;
  while (result == Z_OK)
  {
    stream.next_out = reinterpret_cast<Bytef*>(chunk.data());
    stream.avail_out = static_cast<uInt>(chunk.size());
    result = inflate(&stream, Z_NO_FLUSH);
    scanner.Feed(chunk.data(), chunk.size() - stream.avail_out);
  }
  inflateEnd(&stream);
  return result == Z_STREAM_END;
}
} // namespace

bool Guide::Load(const std::string& url, const std::vector<Channel>& channels, Source source, std::vector<int>& changed)
{
  const std::atomic<bool> stop{false};
  const std::string cache = CacheFile(url);
  kodi::vfs::DeleteFile(OLD_CACHE_FILE);

  const auto began = std::chrono::steady_clock::now();
  const std::string compactFile = CompactFile(cache);
  // the list's copy when it was made from the guide copy for these channels, else the guide copy
  bool compact = false;
  const auto readCopy = [&](std::vector<unsigned char>& data)
  {
    kodi::vfs::FileStatus cacheStatus;
    compact = false;
    if (kodi::vfs::StatFile(cache, cacheStatus) && Download(compactFile, data, stop) && !data.empty())
    {
      const std::string key = CompactKey(cacheStatus, channels);
      compact = LeadingText(data, key.size()) == key;
      if (compact)
        return true;
    }
    data.clear();
    return Download(cache, data, stop) && !data.empty();
  };

  std::vector<unsigned char> data;
  kodi::vfs::FileStatus status;
  // a start takes a copy of any age (the old days are dropped below, the download comes right
  // after it and updates only the changed channels); a reread takes only a recent one
  const bool fresh =
      kodi::vfs::StatFile(cache, status) &&
      (source == Source::CACHE_ONLY || std::time(nullptr) - status.GetModificationTime() < m_cacheHours * 3600);
  const bool fromCache = source != Source::DOWNLOAD && fresh && readCopy(data);
  if (!fromCache && source == Source::CACHE_ONLY)
    return false;
  if (!fromCache)
  {
    data.clear();
    if (!url.empty() && Download(url, data, stop) && !data.empty())
    {
      // the same file again (the guide changes once a day): the card is not written, only the
      // copy's time is set (the age of the copy decides the next download after a start)
      std::vector<unsigned char> cached;
      if (!Download(cache, cached, stop) || cached != data)
      {
        kodi::vfs::CFile file;
        if (file.OpenFileForWrite(cache, true))
          file.Write(data.data(), data.size());
      }
      else
        utime(kodi::vfs::TranslateSpecialProtocol(cache).c_str(), nullptr);
    }
    else
    {
      kodi::Log(ADDON_LOG_WARNING, "Guide - %s not read, using the last copy", RedactUrl(url).c_str());
      data.clear();
      readCopy(data);
    }
  }

  // A clock earlier than this build or than the guide copy is not set yet (after a power cut the
  // box had 27 days less for ten minutes, and the guide came out empty): every day is kept and
  // the guide is read again once the clock is right.
  const time_t now = std::time(nullptr);
  time_t floor = BuildTime();
  if (kodi::vfs::StatFile(cache, status))
    floor = std::max<time_t>(floor, status.GetModificationTime() - 3600);
  m_clockFloor = floor;
  m_clockUnsure = now < floor;
  // Kodi's guide days; the future end moves on until the next load (GUIDE_REFRESH_HOURS): a day more
  const int pastDays = m_pastDays;
  const int futureDays = m_futureDays;
  const time_t from = !m_clockUnsure && pastDays >= 0 ? now - pastDays * 86400 : 0;
  const time_t to = !m_clockUnsure && futureDays >= 0 ? now + (futureDays + 1) * 86400 : 0;
  if (m_clockUnsure)
    kodi::Log(ADDON_LOG_WARNING, "Guide - the clock is not set yet, every day kept");

  std::map<int, std::vector<Programme>> programmes;
  bool scanned = false;
  if (compact)
  {
    XmltvScanner scanner(channels, from, to, m_details);
    scanned = Scan(data, scanner) && !scanner.Programmes().empty();
    if (scanned)
      programmes = std::move(scanner.Programmes());
    else
    {
      // a broken list's copy: the guide copy
      compact = false;
      data.clear();
      Download(cache, data, stop);
    }
  }
  if (!scanned)
  {
    // the whole guide: the list's copy is written from it on the way
    kodi::vfs::FileStatus cacheStatus;
    const bool copying = kodi::vfs::StatFile(cache, cacheStatus);
    GzipWriter copy;
    XmltvScanner scanner(channels, from, to, m_details);
    if (copying)
    {
      copy.Write(CompactKey(cacheStatus, channels));
      copy.Write("<tv>\n");
      scanner.CopyTo(&copy);
    }
    const bool complete = Scan(data, scanner);
    if (!complete && scanner.Programmes().empty())
    {
      kodi::Log(ADDON_LOG_ERROR, "Guide - no guide");
      return false;
    }
    std::vector<unsigned char>().swap(data);
    std::vector<unsigned char> packed;
    copy.Write("</tv>\n");
    if (copying && complete && copy.Finish(packed))
    {
      kodi::vfs::CFile file;
      if (file.OpenFileForWrite(compactFile, true))
        file.Write(packed.data(), packed.size());
    }
    programmes = std::move(scanner.Programmes());
  }
  std::vector<unsigned char>().swap(data);
  for (auto& entry : programmes)
    std::sort(entry.second.begin(), entry.second.end(),
              [](const Programme& left, const Programme& right) { return left.start < right.start; });

  const size_t withGuide = programmes.size();
  size_t programmeCount = 0;
  size_t bytes = 0;
  for (const auto& channel : programmes)
  {
    programmeCount += channel.second.size();
    bytes += channel.second.capacity() * sizeof(Programme);
    for (const Programme& programme : channel.second)
    {
      // the texts longer than the string's own room (15 characters) are allocated
      for (const std::string* text : {&programme.title, &programme.episodeName, &programme.plot, &programme.genre,
                                      &programme.icon, &programme.cast, &programme.director})
        bytes += text->capacity() > 15 ? text->capacity() + 1 : 0;
    }
  }
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    // Only the time both loads cover is compared: Kodi's days move on between loads and every
    // new guide file starts a day later and ends a day later. Kodi reads the new days itself with
    // its own guide update and keeps the dropped ones; a programme changed inside is what it needs.
    const time_t compareFrom = std::max(from, m_loadedFrom);
    const time_t compareTo = !to ? m_loadedTo : !m_loadedTo ? to : std::min(to, m_loadedTo);
    for (const Channel& channel : channels)
    {
      const auto current = programmes.find(channel.uid);
      const auto before = m_programmes.find(channel.uid);
      const bool hasCurrent = current != programmes.end() && !current->second.empty();
      const bool hadBefore = before != m_programmes.end() && !before->second.empty();
      if (hasCurrent != hadBefore)
        changed.push_back(channel.uid);
      else if (hasCurrent)
      {
        const time_t dataFrom = std::max(current->second.front().start, before->second.front().start);
        // the shorter guide's last programme may be cut: compared up to its start
        const time_t dataTo = std::min(current->second.back().start, before->second.back().start);
        if (!SameInRange(current->second, before->second, std::max(compareFrom, dataFrom),
                         compareTo ? std::min(compareTo, dataTo) : dataTo))
          changed.push_back(channel.uid);
      }
    }
    m_programmes = std::move(programmes);
    m_loadedFrom = from;
    m_loadedTo = to;
    m_stats.channels = withGuide;
    m_stats.programmes = programmeCount;
    m_stats.bytes = bytes;
    m_stats.changed = changed.size();
    m_stats.loadedAt = std::time(nullptr);
    m_stats.fileTime = kodi::vfs::StatFile(cache, status) ? status.GetModificationTime() : 0;
  }
  const long long took =
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count();
  kodi::Log(ADDON_LOG_INFO,
            "Guide - %zu of %zu channels have a guide, %zu programmes (days %d/%d), %zu changed, %lld ms%s", withGuide,
            channels.size(), programmeCount, m_pastDays.load(), m_futureDays.load(), changed.size(), took,
            compact ? " (the list's copy)" : "");
  // the unpacked text and the old guide were freed: give the memory back to the system
  malloc_trim(0);
  return true;
}

int GenreType(const std::string& genre)
{
  // the first match wins: "serial animowany" is for children, "film dokumentalny" a documentary
  static const std::vector<std::pair<int, std::vector<const char*>>> rules = {
      {EPG_EVENT_CONTENTMASK_CHILDRENYOUTH,
       {"dla dzieci", "animowan", "bajk", "dla młodzieży", "children", "kids", "cartoon", "anim"}},
      {EPG_EVENT_CONTENTMASK_EDUCATIONALSCIENCE,
       {"dokument", "reportaż", "przyrod", "nauk", "edukac", "kurs ", "histori", "documentary", "nature", "science"}},
      {EPG_EVENT_CONTENTMASK_SPORTS,
       {"sport",   "piłk",         "football",   "soccer",     "basketball", "koszyk", "hockey",    "hokej",
        "rugby",   "snooker",      "tenis",      "tennis",     "boks",       "boxing", "mma",       "skoki",
        "narciar", "łyżwiar",      "biegi",      "kolarstw",   "siatk",      "żużel",  "formuła",   "motorsport",
        "golf",    "nfl",          "nba",        "nhl",        "ncaa",       "liga",   "league",    "mecz",
        "puchar",  "championship", "qualifiers", "grand prix", "wrestling",  "darts",  "lekkoatlet"}},
      {EPG_EVENT_CONTENTMASK_NEWSCURRENTAFFAIRS,
       {"informac", "wiadomości", "news", "publicyst", "pogoda", "weather", "polity"}},
      {EPG_EVENT_CONTENTMASK_MUSICBALLETDANCE, {"muzy", "koncert", "music", "teledysk", "opera", "balet", "dance"}},
      {EPG_EVENT_CONTENTMASK_SHOW,
       {"rozrywk", "teleturniej", "reality", "talk", "show", "kabaret", "quiz", "entertainment", "game"}},
      {EPG_EVENT_CONTENTMASK_ARTSCULTURE, {"kultur", "teatr", "sztuk", "religi", "arts", "culture"}},
      {EPG_EVENT_CONTENTMASK_LEISUREHOBBIES,
       {"kulinar", "turyst", "motoryz", "poradnik", "mody", "hobby", "podróż", "komputer", "lifestyle", "travel",
        "cooking", "magazyn", "magazin"}},
      {EPG_EVENT_CONTENTMASK_MOVIEDRAMA,
       {"film", "serial", "dramat", "komedi", "thriller", "horror", "telenowel", "kryminał", "sensac", "western",
        "fantasy", "przygod", "movie", "series", "drama", "comedy", "romans", "obyczaj", "akcj"}},
      {EPG_EVENT_CONTENTMASK_SOCIALPOLITICALECONOMICS, {"społ", "ekonom", "biznes", "business", "finans"}},
  };
  std::string text;
  for (const char character : genre)
    text += static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
  for (const auto& rule : rules)
  {
    for (const char* word : rule.second)
    {
      if (text.find(word) != std::string::npos)
        return rule.first;
    }
  }
  return 0;
}

bool Guide::Find(int channelUid, time_t start, Programme& programme)
{
  std::lock_guard<std::mutex> lock(m_mutex);
  const auto found = m_programmes.find(channelUid);
  if (found == m_programmes.end())
    return false;
  for (const Programme& item : found->second)
  {
    if (item.start == start)
    {
      programme = item;
      return true;
    }
  }
  return false;
}

std::vector<Programme> Guide::Get(int channelUid, time_t from, time_t to)
{
  std::lock_guard<std::mutex> lock(m_mutex);
  std::vector<Programme> result;
  const auto found = m_programmes.find(channelUid);
  if (found == m_programmes.end())
    return result;
  for (const Programme& programme : found->second)
  {
    if (programme.end > from && programme.start < to)
      result.push_back(programme);
  }
  return result;
}

} // namespace notoco
