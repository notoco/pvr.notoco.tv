#include "Utils.h"

#include "Xtream.h"

#include <malloc.h>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <sstream>

#include <kodi/Filesystem.h>
#include <kodi/General.h>

namespace notoco
{

void ReleaseMemory()
{
#if defined(__ANDROID__)
#if __ANDROID_API__ >= 28
  mallopt(M_PURGE, 0); // older Android: Scudo/jemalloc return the memory on their own
#endif
#else
  malloc_trim(0);
#endif
}

namespace
{
constexpr int SERVER_FAILURES = 3;

std::mutex serverMutex;
std::string backupServer;
bool useBackup = false;
int serverFailures = 0;

// scheme://host:port of an http(s) URL (not special://, a file): the start, the length
bool HostPart(const std::string& url, size_t& start, size_t& length)
{
  const size_t scheme = url.find("://");
  if (scheme == std::string::npos || url.rfind("http", 0) != 0)
    return false;
  start = scheme + 3;
  const size_t end = url.find('/', start);
  length = (end == std::string::npos ? url.size() : end) - start;
  return true;
}

bool SegmentTimes(const std::string& url, time_t& start, double& seconds)
{
  // an Xtream archive segment carries its start in the name, the duration stays from the playlist
  if (XtreamSegmentTime(url, start))
  {
    seconds = 0;
    return true;
  }
  const size_t position = url.find("dvr-");
  if (position == std::string::npos)
    return false;
  std::tm parts{};
  int milliseconds = 0;
  if (std::sscanf(url.c_str() + position + 4, "%d/%d/%d/%d/%d/%d-%d", &parts.tm_year, &parts.tm_mon, &parts.tm_mday,
                  &parts.tm_hour, &parts.tm_min, &parts.tm_sec, &milliseconds) != 7)
    return false;
  parts.tm_year -= 1900;
  parts.tm_mon -= 1;
  start = timegm(&parts);
  seconds = milliseconds / 1000.0;
  return true;
}
} // namespace

std::string RedactUrl(const std::string& url)
{
  std::string redacted = url.substr(0, url.find('?'));
  if (!XtreamActive())
    return redacted;
  // an Xtream URL has the login in its path: /live/<user>/<password>/..., /timeshift/<user>/<password>/...
  for (const char* kind : {"/live/", "/timeshift/"})
  {
    const size_t start = redacted.find(kind);
    if (start == std::string::npos)
      continue;
    const size_t user = start + std::strlen(kind);
    const size_t slash = redacted.find('/', user);
    const size_t end = slash == std::string::npos ? std::string::npos : redacted.find('/', slash + 1);
    if (end != std::string::npos)
      redacted.replace(user, end - user, "***/***");
  }
  return redacted;
}

void SetBackupServer(const std::string& hostPort)
{
  std::lock_guard<std::mutex> lock(serverMutex);
  backupServer = hostPort;
  useBackup = false;
  serverFailures = 0;
}

std::string ServerUrl(const std::string& url)
{
  std::lock_guard<std::mutex> lock(serverMutex);
  size_t start, length;
  if (!useBackup || backupServer.empty() || !HostPart(url, start, length))
    return url;
  return url.substr(0, start) + backupServer + url.substr(start + length);
}

std::string ActiveServer(const std::string& url)
{
  const std::string active = ServerUrl(url);
  size_t start, length;
  return HostPart(active, start, length) ? active.substr(start, length) : std::string();
}

void ReportServer(bool ok)
{
  {
    std::lock_guard<std::mutex> lock(serverMutex);
    if (ok)
    {
      serverFailures = 0;
      return;
    }
    if (backupServer.empty() || ++serverFailures < SERVER_FAILURES)
      return;
    serverFailures = 0;
    useBackup = !useBackup;
  }
  kodi::Log(ADDON_LOG_WARNING, "Server - %d failures, switched to the %s server", SERVER_FAILURES,
            useBackup ? "backup" : "main");
  kodi::QueueNotification(QUEUE_WARNING, "Notoco TV", kodi::addon::GetLocalizedString(useBackup ? 30020 : 30021));
}

bool Download(const std::string& url, std::vector<unsigned char>& data, const std::atomic<bool>& stop)
{
  kodi::vfs::CFile file;
  if (!file.OpenFile(ServerUrl(url), ADDON_READ_NO_CACHE))
    return false;
  const int64_t size = file.GetLength();
  if (size > 0)
    data.reserve(data.size() + static_cast<size_t>(size));
  unsigned char chunk[READ_CHUNK];
  ssize_t length;
  while (!stop && (length = file.Read(chunk, sizeof(chunk))) > 0)
    data.insert(data.end(), chunk, chunk + length);
  file.Close();
  return !stop && length == 0;
}

bool DownloadResolved(const std::string& url, std::vector<unsigned char>& data, const std::atomic<bool>& stop,
                      std::string& effectiveUrl)
{
  effectiveUrl.clear();
  kodi::vfs::CFile file;
  // cURL (not OpenFile) so the URL after any redirects can be read
  if (!file.CURLCreate(ServerUrl(url)) || !file.CURLOpen(ADDON_READ_NO_CACHE))
    return false;
  unsigned char chunk[READ_CHUNK];
  ssize_t length;
  while (!stop && (length = file.Read(chunk, sizeof(chunk))) > 0)
    data.insert(data.end(), chunk, chunk + length);
  effectiveUrl = file.GetPropertyValue(ADDON_FILE_PROPERTY_EFFECTIVE_URL, "");
  file.Close();
  return !stop && length == 0;
}

bool ParsePlaylist(const std::string& playlistUrl, const std::string& content, std::vector<Segment>& segments,
                   double& targetDuration)
{
  const std::string path = playlistUrl.substr(0, playlistUrl.find('?'));
  const std::string directory = path.substr(0, path.rfind('/') + 1);
  const std::string host = path.substr(0, path.find('/', path.find("://") + 3));

  int64_t sequence = 0;
  double duration = 0;
  bool segmentFollows = false;
  std::istringstream stream(content);
  std::string line;
  while (std::getline(stream, line))
  {
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    if (line.empty())
      continue;

    if (line.rfind("#EXT-X-MEDIA-SEQUENCE:", 0) == 0)
      sequence = std::stoll(line.substr(22));
    else if (line.rfind("#EXT-X-TARGETDURATION:", 0) == 0)
      targetDuration = std::stod(line.substr(22));
    else if (line.rfind("#EXTINF:", 0) == 0)
    {
      segmentFollows = true;
      duration = std::stod(line.substr(8));
    }
    else if (line[0] != '#' && segmentFollows)
    {
      Segment segment;
      segment.sequence = sequence++;
      segment.url = line.rfind("http", 0) == 0 ? line : (line[0] == '/' ? host : directory) + line;
      segment.duration = duration;
      double named;
      if (SegmentTimes(segment.url, segment.start, named) && named > 0)
        segment.duration = named;
      segments.push_back(segment);
      segmentFollows = false;
    }
  }
  return !segments.empty();
}

std::string ArchivePlaylistUrl(const std::string& liveUrl, time_t from, time_t seconds)
{
  if (XtreamActive())
    return XtreamArchiveUrl(liveUrl, from, seconds);
  const size_t mono = liveUrl.find("/mono.m3u8");
  if (mono == std::string::npos)
    return {};
  return liveUrl.substr(0, mono) + "/mono-" + std::to_string(from) + "-" + std::to_string(seconds) + ".m3u8" +
         liveUrl.substr(mono + 10);
}

} // namespace notoco
