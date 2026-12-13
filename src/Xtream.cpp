#include "Xtream.h"

#include "Utils.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

#include <kodi/General.h>

namespace notoco
{

namespace
{
std::mutex stateMutex;
std::atomic<bool> active{false}; // read without the lock: RedactUrl() asks it from anywhere
std::string baseUrl;             // scheme://host[:port]
std::string username;            // raw (as in the account URL)
std::string password;
long offsetSeconds = 0; // server local time - UTC

// The value of a query parameter (name=value) in a URL, empty when absent.
std::string QueryValue(const std::string& url, const std::string& name)
{
  const std::string key = name + "=";
  size_t position = url.find('?');
  while (position != std::string::npos)
  {
    const size_t start = position + 1;
    if (url.compare(start, key.size(), key) == 0)
    {
      const size_t end = url.find('&', start + key.size());
      return url.substr(start + key.size(), end == std::string::npos ? std::string::npos : end - start - key.size());
    }
    position = url.find('&', start);
  }
  return {};
}

// FNV-1a, the same stable id as the M3U channels (kept across restarts and builds)
int StableId(const std::string& text)
{
  uint32_t hash = 2166136261u;
  for (const char character : text)
  {
    hash ^= static_cast<unsigned char>(character);
    hash *= 16777619u;
  }
  return static_cast<int>(hash & 0x7FFFFFFF);
}

// scheme://host[:port] of an http(s) URL, without the path.
std::string BaseOf(const std::string& url)
{
  const size_t scheme = url.find("://");
  if (scheme == std::string::npos)
    return {};
  const size_t slash = url.find('/', scheme + 3);
  return slash == std::string::npos ? url : url.substr(0, slash);
}

// The stream id of an Xtream live URL (.../live/user/pass/<id>.ext), empty when not one.
std::string StreamIdOf(const std::string& liveUrl)
{
  if (liveUrl.find("/live/") == std::string::npos)
    return {};
  const size_t path = liveUrl.find('?');
  const std::string withoutQuery = liveUrl.substr(0, path);
  const size_t slash = withoutQuery.rfind('/');
  if (slash == std::string::npos)
    return {};
  const size_t dot = withoutQuery.rfind('.');
  const size_t idStart = slash + 1;
  const size_t idEnd = dot != std::string::npos && dot > slash ? dot : withoutQuery.size();
  return withoutQuery.substr(idStart, idEnd - idStart);
}

// A minimal reader of the flat JSON of the Xtream player_api: each object is flat (only an array of
// numbers nests), so the needed values are read by key without a full JSON parser.

// The JSON value after "key": inside one object's text (a quoted string unescaped, or a bare token).
std::string ValueOf(const std::string& object, const std::string& key)
{
  const std::string needle = "\"" + key + "\"";
  size_t position = object.find(needle);
  if (position == std::string::npos)
    return {};
  position = object.find(':', position + needle.size());
  if (position == std::string::npos)
    return {};
  ++position;
  while (position < object.size() && (object[position] == ' ' || object[position] == '\t'))
    ++position;
  if (position >= object.size())
    return {};
  if (object[position] == '"')
  {
    std::string value;
    for (++position; position < object.size() && object[position] != '"'; ++position)
    {
      if (object[position] == '\\' && position + 1 < object.size())
      {
        const char next = object[++position];
        if (next == 'u' && position + 4 < object.size())
        {
          // \uXXXX as UTF-8 (a surrogate pair joined): accented names such as "OGÓLNE"
          unsigned long code = std::strtoul(object.substr(position + 1, 4).c_str(), nullptr, 16);
          position += 4;
          if (code >= 0xD800 && code < 0xDC00 && position + 6 < object.size() && object[position + 1] == '\\' &&
              object[position + 2] == 'u')
          {
            const unsigned long low = std::strtoul(object.substr(position + 3, 4).c_str(), nullptr, 16);
            code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
            position += 6;
          }
          if (code < 0x80)
            value += static_cast<char>(code);
          else if (code < 0x800)
          {
            value += static_cast<char>(0xC0 | (code >> 6));
            value += static_cast<char>(0x80 | (code & 0x3F));
          }
          else if (code < 0x10000)
          {
            value += static_cast<char>(0xE0 | (code >> 12));
            value += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
            value += static_cast<char>(0x80 | (code & 0x3F));
          }
          else
          {
            value += static_cast<char>(0xF0 | (code >> 18));
            value += static_cast<char>(0x80 | ((code >> 12) & 0x3F));
            value += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
            value += static_cast<char>(0x80 | (code & 0x3F));
          }
        }
        else
          value += next == 'n' ? '\n' : next == 't' ? '\t' : next; // \/ \" \\ keep the next character
      }
      else
        value += object[position];
    }
    return value;
  }
  const size_t end = object.find_first_of(",}", position);
  std::string value = object.substr(position, end == std::string::npos ? std::string::npos : end - position);
  value.erase(0, value.find_first_not_of(" \t"));
  value.erase(value.find_last_not_of(" \t") + 1);
  return value;
}

// The top-level objects of a JSON array (each from its '{' to the matching '}').
std::vector<std::string> Objects(const std::string& json)
{
  std::vector<std::string> objects;
  int depth = 0;
  bool inString = false;
  bool escape = false;
  size_t start = 0;
  for (size_t index = 0; index < json.size(); ++index)
  {
    const char character = json[index];
    if (escape)
    {
      escape = false;
      continue;
    }
    if (inString)
    {
      if (character == '\\')
        escape = true;
      else if (character == '"')
        inString = false;
      continue;
    }
    if (character == '"')
      inString = true;
    else if (character == '{')
    {
      if (depth == 0)
        start = index;
      ++depth;
    }
    else if (character == '}')
    {
      if (--depth == 0)
        objects.push_back(json.substr(start, index - start + 1));
    }
  }
  return objects;
}

// The server's local-time UTC offset (seconds) from player_api server_info.
long ReadOffset(const std::string& base, const std::string& user, const std::string& pass)
{
  const std::string url = base + "/player_api.php?username=" + user + "&password=" + pass;
  std::vector<unsigned char> data;
  const std::atomic<bool> stop{false};
  if (!Download(url, data, stop))
    return 0;
  const std::string json(data.begin(), data.end());
  const size_t server = json.find("\"server_info\"");
  const std::string info = server == std::string::npos ? json : json.substr(server);
  const std::string timeNow = ValueOf(info, "time_now");    // "YYYY-MM-DD HH:MM:SS" (local)
  const std::string stamp = ValueOf(info, "timestamp_now"); // epoch (UTC) at the server
  if (timeNow.size() < 19)
    return 0;
  std::tm parts{};
  if (std::sscanf(timeNow.c_str(), "%d-%d-%d %d:%d:%d", &parts.tm_year, &parts.tm_mon, &parts.tm_mday, &parts.tm_hour,
                  &parts.tm_min, &parts.tm_sec) != 6)
    return 0;
  parts.tm_year -= 1900;
  parts.tm_mon -= 1;
  const time_t localAsUtc = timegm(&parts);
  const time_t serverNow = stamp.empty() ? std::time(nullptr) : static_cast<time_t>(std::atoll(stamp.c_str()));
  // round to whole minutes: the offset is a timezone, the two clocks differ by seconds at most
  return static_cast<long>((localAsUtc - serverNow + (localAsUtc >= serverNow ? 30 : -30)) / 60) * 60;
}
} // namespace

bool XtreamDetect(const std::string& listUrl)
{
  const bool looksXtream =
      (listUrl.find("get.php") != std::string::npos || listUrl.find("player_api.php") != std::string::npos) &&
      !QueryValue(listUrl, "username").empty() && !QueryValue(listUrl, "password").empty();
  if (!looksXtream)
  {
    std::lock_guard<std::mutex> lock(stateMutex);
    active = false;
    return false;
  }
  const std::string base = BaseOf(listUrl);
  const std::string user = QueryValue(listUrl, "username");
  const std::string pass = QueryValue(listUrl, "password");
  const long offset = ReadOffset(base, user, pass); // a network read, outside the lock
  {
    std::lock_guard<std::mutex> lock(stateMutex);
    baseUrl = base;
    username = user;
    password = pass;
    offsetSeconds = offset;
    active = true;
  }
  kodi::Log(ADDON_LOG_INFO, "Xtream - panel %s, server offset %ld min", RedactUrl(base).c_str(), offset / 60);
  return true;
}

bool XtreamActive()
{
  return active;
}

std::string XtreamGuideUrl()
{
  std::lock_guard<std::mutex> lock(stateMutex);
  if (!active)
    return {};
  return baseUrl + "/xmltv.php?username=" + username + "&password=" + password;
}

bool XtreamLoadChannels(std::vector<Channel>& channels)
{
  std::string base, user, pass;
  {
    std::lock_guard<std::mutex> lock(stateMutex);
    if (!active)
      return false;
    base = baseUrl;
    user = username;
    pass = password;
  }

  const std::atomic<bool> stop{false};
  std::vector<unsigned char> categoryData;
  std::vector<unsigned char> streamData;
  const std::string account = "username=" + user + "&password=" + pass;
  if (!Download(base + "/player_api.php?" + account + "&action=get_live_categories", categoryData, stop) ||
      !Download(base + "/player_api.php?" + account + "&action=get_live_streams", streamData, stop))
  {
    kodi::Log(ADDON_LOG_ERROR, "Xtream - cannot read the channels of %s", RedactUrl(base).c_str());
    return false;
  }

  std::vector<std::pair<std::string, std::string>> categories; // id -> name
  for (const std::string& object : Objects(std::string(categoryData.begin(), categoryData.end())))
    categories.emplace_back(ValueOf(object, "category_id"), ValueOf(object, "category_name"));

  channels.clear();
  for (const std::string& object : Objects(std::string(streamData.begin(), streamData.end())))
  {
    const std::string streamId = ValueOf(object, "stream_id");
    if (streamId.empty())
      continue;
    Channel channel;
    channel.name = ValueOf(object, "name");
    channel.tvgId = ValueOf(object, "epg_channel_id");
    channel.tvgName = channel.name;
    channel.logo = ValueOf(object, "stream_icon");
    channel.url = base + "/live/" + user + "/" + pass + "/" + streamId + ".m3u8";
    channel.archiveDays = std::atoi(ValueOf(object, "tv_archive_duration").c_str());
    if (channel.archiveDays == 0 && ValueOf(object, "tv_archive") == "1")
      channel.archiveDays = 1;
    const std::string number = ValueOf(object, "num");
    channel.number = number.empty() ? 0 : std::atoi(number.c_str());
    const std::string categoryId = ValueOf(object, "category_id");
    for (const auto& category : categories)
    {
      if (category.first == categoryId && !category.second.empty())
      {
        channel.groups.push_back(category.second);
        break;
      }
    }
    channel.uid = StableId(streamId); // a panel repeats names, its stream ids are unique and stable
    if (channel.number <= 0)
      channel.number = static_cast<int>(channels.size()) + 1;
    channels.push_back(channel);
  }
  kodi::Log(ADDON_LOG_INFO, "Xtream - %zu channels", channels.size());
  return !channels.empty();
}

namespace
{
// The timeshift URL (.m3u8 playlist or .ts file) of an Xtream live URL for a UTC range
std::string TimeshiftUrl(const std::string& liveUrl, time_t from, time_t seconds, const char* extension)
{
  std::string base, user, pass;
  long offset;
  {
    std::lock_guard<std::mutex> lock(stateMutex);
    if (!active)
      return {};
    base = baseUrl;
    user = username;
    pass = password;
    offset = offsetSeconds;
  }
  const std::string streamId = StreamIdOf(liveUrl);
  if (streamId.empty())
    return {};
  const time_t local = from + offset;
  std::tm parts{};
  gmtime_r(&local, &parts);
  char when[32];
  std::snprintf(when, sizeof(when), "%04d-%02d-%02d:%02d-%02d", parts.tm_year + 1900, parts.tm_mon + 1, parts.tm_mday,
                parts.tm_hour, parts.tm_min);
  const long minutes = std::max<long>(1, (static_cast<long>(seconds) + 59) / 60);
  return base + "/timeshift/" + user + "/" + pass + "/" + std::to_string(minutes) + "/" + when + "/" + streamId +
         extension;
}
} // namespace

std::string XtreamArchiveUrl(const std::string& liveUrl, time_t from, time_t seconds)
{
  return TimeshiftUrl(liveUrl, from, seconds, ".m3u8");
}

bool XtreamMinuteReady(time_t minuteStart, time_t now)
{
  // the minute's file appears a few seconds after the minute ends
  constexpr time_t READY_SECONDS = 10;
  return minuteStart + 60 + READY_SECONDS <= now;
}

bool XtreamSegmentTime(const std::string& url, time_t& start)
{
  long offset;
  {
    std::lock_guard<std::mutex> lock(stateMutex);
    if (!active)
      return false;
    offset = offsetSeconds;
  }
  // .../YYYY-MM-DD:HH-MM.ts (the time is the server's local time)
  const size_t extension = url.find(".ts");
  if (extension == std::string::npos || extension < 16)
    return false;
  const size_t slash = url.rfind('/', extension);
  if (slash == std::string::npos)
    return false;
  std::tm parts{};
  if (std::sscanf(url.c_str() + slash + 1, "%d-%d-%d:%d-%d", &parts.tm_year, &parts.tm_mon, &parts.tm_mday,
                  &parts.tm_hour, &parts.tm_min) != 5)
    return false;
  parts.tm_year -= 1900;
  parts.tm_mon -= 1;
  start = timegm(&parts) - offset;
  return true;
}

bool XtreamArchive::Open(const std::string& liveUrl, time_t from)
{
  constexpr time_t SPAN = 4 * 3600; // as much archive as one Flussonic open
  Close();
  const time_t now = std::time(nullptr);
  m_start = from - from % 60; // the file starts at a whole minute (the offset is whole minutes)
  m_end = m_start + SPAN;
  while (m_end > m_start && !XtreamMinuteReady(m_end - 60, now))
    m_end -= 60;
  if (m_end <= m_start)
    return false;
  const std::string url = TimeshiftUrl(liveUrl, m_start, m_end - m_start, ".ts");
  if (url.empty() || !m_file.OpenFile(url, ADDON_READ_NO_CACHE) || m_file.GetLength() <= 0)
  {
    m_file.Close();
    kodi::Log(ADDON_LOG_ERROR, "Xtream - no archive file from %lld", static_cast<long long>(m_start));
    return false;
  }
  m_url = url;
  m_length = m_file.GetLength();
  kodi::Log(ADDON_LOG_INFO, "Xtream - archive file of %lld min, %lld MB",
            static_cast<long long>((m_end - m_start) / 60), static_cast<long long>(m_file.GetLength() / 1048576));
  return true;
}

int XtreamArchive::Read(unsigned char* buffer, unsigned int size)
{
  constexpr int64_t BLOCK = 1024 * 1024;
  constexpr int64_t WALK_BLOCK = 8 * BLOCK; // FFmpeg walks back from a seek past the target
  constexpr size_t MAX_BYTES = 40 * BLOCK;
  if (size == 0)
    return 0;
  for (const Block& block : m_blocks)
  {
    if (m_position >= block.start && m_position < block.start + static_cast<int64_t>(block.data.size()))
    {
      const size_t offset = static_cast<size_t>(m_position - block.start);
      const size_t length = std::min<size_t>(size, block.data.size() - offset);
      std::memcpy(buffer, block.data.data() + offset, length);
      m_position += static_cast<int64_t>(length);
      return static_cast<int>(length);
    }
  }
  if (m_position == m_filePosition)
  {
    const ssize_t length = ReadFile(buffer, size);
    if (length < 0)
      return -1;
    m_position += length;
    return static_cast<int>(length);
  }
  // a jump: the block around the position, read once; a jump just before the newest block is a walk
  // back, read in a bigger piece
  Block block;
  block.start = m_position - m_position % BLOCK;
  int64_t length = BLOCK;
  if (!m_blocks.empty() && m_position < m_blocks.front().start && m_blocks.front().start - m_position <= 2 * BLOCK)
  {
    block.start = std::max<int64_t>(0, m_blocks.front().start - WALK_BLOCK);
    length = m_blocks.front().start - block.start;
  }
  if (!Reposition(block.start, false))
    return -1;
  block.data.resize(static_cast<size_t>(length));
  size_t filled = 0;
  while (filled < block.data.size())
  {
    const ssize_t got = ReadFile(block.data.data() + filled, block.data.size() - filled);
    if (got <= 0)
      break;
    filled += static_cast<size_t>(got);
  }
  if (filled == 0 || m_position >= m_filePosition)
    return 0;
  block.data.resize(filled);
  m_blocks.push_front(std::move(block));
  size_t bytes = 0;
  for (auto it = m_blocks.begin(); it != m_blocks.end(); ++it)
  {
    bytes += it->data.size();
    if (bytes > MAX_BYTES)
    {
      m_blocks.erase(it, m_blocks.end());
      break;
    }
  }
  return Read(buffer, size);
}

bool XtreamArchive::Reposition(int64_t position, bool reopen)
{
  constexpr int ATTEMPTS = 4;
  for (int attempt = 0; attempt < ATTEMPTS; ++attempt)
  {
    if (attempt > 0)
      std::this_thread::sleep_for(std::chrono::milliseconds(300 * attempt));
    // a failed connection is opened again (a seek to its own position would keep the failure)
    if (reopen || attempt > 0)
    {
      kodi::Log(ADDON_LOG_WARNING, "Xtream - archive connection again at %lld (%d)", static_cast<long long>(position),
                attempt + 1);
      m_file.Close();
      if (!m_file.OpenFile(m_url, ADDON_READ_NO_CACHE))
        continue;
    }
    if (m_file.Seek(position, SEEK_SET) == position)
    {
      m_filePosition = position;
      return true;
    }
  }
  kodi::Log(ADDON_LOG_ERROR, "Xtream - archive request failed at %lld", static_cast<long long>(position));
  return false;
}

ssize_t XtreamArchive::ReadFile(unsigned char* buffer, size_t size)
{
  ssize_t length = m_file.Read(buffer, size);
  // an error, or an end before the end of the file: the connection again at the same place
  if ((length < 0 || (length == 0 && m_filePosition < m_length)) && Reposition(m_filePosition, true))
    length = m_file.Read(buffer, size);
  if (length > 0)
    m_filePosition += length;
  return length;
}

int64_t XtreamArchive::Seek(int64_t position, int whence)
{
  int64_t target = position;
  if (whence == SEEK_CUR)
    target = m_position + position;
  else if (whence == SEEK_END)
    target = m_length + position;
  else if (whence != SEEK_SET)
    return -1;
  if (target < 0)
    return -1;
  m_position = target;
  return m_position;
}

int64_t XtreamArchive::Length()
{
  return m_length;
}

void XtreamArchive::Close()
{
  m_file.Close();
  m_blocks.clear();
  m_url.clear();
  m_length = 0;
  m_position = 0;
  m_filePosition = 0;
}

bool XtreamArchive::GetTimes(time_t& start, int64_t& endMicroseconds) const
{
  start = m_start;
  endMicroseconds = static_cast<int64_t>(m_end - m_start) * 1000000;
  return true;
}

} // namespace notoco
