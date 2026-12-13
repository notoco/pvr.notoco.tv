#include "Client.h"

#include "Utils.h"
#include "Xtream.h"

#include <kodi/General.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <kodi/gui/dialogs/Numeric.h>
#include <kodi/gui/dialogs/OK.h>
#include <kodi/gui/dialogs/Select.h>
#include <kodi/gui/dialogs/TextViewer.h>

namespace notoco
{

namespace
{
constexpr unsigned int TIMER_MANUAL = 1;
constexpr unsigned int TIMER_GUIDE = 2;
constexpr time_t ARCHIVE_LEAD = 0;         // seconds an archive programme starts before its guide time
constexpr int ARCHIVE_CHOICE_SECONDS = 30; // the chosen archive start waits this long for Kodi
constexpr int PLAYLIST_REFRESH_HOURS = 4;
constexpr int GUIDE_REFRESH_HOURS = 12;
constexpr int TRIM_AFTER_SECONDS = 30; // Kodi has freed its player buffers by then
const char* const OPENED_PROGRAMME_FILE = "special://profile/addon_data/pvr.notoco.tv/opened.txt";
} // namespace

Client::Client(const kodi::addon::IInstanceInfo& instance) : CInstancePVRClient(instance)
{
  ReadSettings();

  const std::string playlist = PlaylistPath();
  if (!playlist.empty() && LoadPlaylist(playlist, m_allChannels))
    ApplyChannelFilter();
  // A recent guide copy is read before Kodi asks for the guide: its first update has it all, with
  // no update requests for every channel right after (Kodi 22 once deadlocked its guide update,
  // its progress bar and the GUI in such a burst after the add-on was enabled).
  std::vector<int> changed;
  m_guide.SetWindow(EpgMaxPastDays(), EpgMaxFutureDays());
  m_guideReady = m_guide.Load(GuideUrl(), m_channels, Guide::Source::CACHE_ONLY, changed);

  Recorder::Callbacks callbacks;
  callbacks.channelUrl = [this](int channelUid)
  {
    Channel channel;
    return FindChannel(channelUid, channel) ? channel.url : std::string();
  };
  callbacks.folder = [this] { return RecordingFolder(); };
  callbacks.timersChanged = [this] { TriggerTimerUpdate(); };
  callbacks.recordingsChanged = [this] { TriggerRecordingUpdate(); };
  m_recorder = std::make_unique<Recorder>(callbacks);
  m_recorder->SetOptions(m_recorderOptions);
  m_recorder->Start();

  m_refreshThread = std::thread([this] { Refresh(); });
}

Client::~Client()
{
  m_stop = true;
  m_stopCondition.notify_all();
  if (m_refreshThread.joinable())
    m_refreshThread.join();
  if (m_askThread.joinable())
    m_askThread.join();
  if (m_toolThread.joinable())
    m_toolThread.join();
  m_recorder->Stop();
  m_liveReader.Close();
  m_archiveReader.Close();
}

/***************************************************************************
 * Settings
 **************************************************************************/

namespace
{
// "News;Sport" -> {"News", "Sport"} (a group name never has a ';', the list splits on it)
std::vector<std::string> SplitGroups(const std::string& text)
{
  std::vector<std::string> groups;
  size_t start = 0;
  while (start < text.size())
  {
    size_t end = text.find(';', start);
    if (end == std::string::npos)
      end = text.size();
    if (end > start)
      groups.push_back(text.substr(start, end - start));
    start = end + 1;
  }
  return groups;
}

std::string LocalClock(time_t time)
{
  if (time <= 0)
    return "-";
  char text[32];
  std::tm parts{};
  localtime_r(&time, &parts);
  std::strftime(text, sizeof(text), "%d.%m %H:%M", &parts);
  return text;
}

// "VmRSS:  512000 kB" of this process (Kodi), in MB; 0 when unknown
long long ProcessMegabytes(const char* field)
{
  std::FILE* file = std::fopen("/proc/self/status", "r");
  if (!file)
    return 0;
  char line[128];
  long long kilobytes = 0;
  const size_t length = std::strlen(field);
  while (std::fgets(line, sizeof(line), file))
  {
    if (std::strncmp(line, field, length) == 0 && line[length] == ':')
    {
      kilobytes = std::atoll(line + length + 1);
      break;
    }
  }
  std::fclose(file);
  return kilobytes / 1024;
}

std::string Text(int id)
{
  return kodi::addon::GetLocalizedString(id);
}

// a localized printf format filled in
template <typename... Values>
std::string Format(int id, Values... values)
{
  char text[512];
  std::snprintf(text, sizeof(text), Text(id).c_str(), values...);
  return text;
}

void Notify(const std::string& message, QueueMsg type = QUEUE_INFO)
{
  kodi::QueueNotification(type, "Notoco TV", message);
}

// a path on the network (the provider's list): read only while no stream plays
bool IsRemote(const std::string& path)
{
  return path.rfind("http://", 0) == 0 || path.rfind("https://", 0) == 0;
}

constexpr size_t PREFETCH_SEGMENTS[] = {2, 3, 5};
constexpr size_t MAX_SLOW_OPENS = 5;
} // namespace

void Client::ReadSettings()
{
  using namespace kodi::addon;
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_playlistPath = GetSettingString(GetSettingInt("playlistSource", 0) == 1 ? "playlistUrl" : "playlist");
    m_guideUrl = GetSettingString("guideUrl");
    m_recordingFolder = GetSettingString("recordingFolder");
    m_backupServer = GetSettingString("backupServer");
    m_groupFilter = SplitGroups(GetSettingString("groups"));
    m_lastCommand = GetSettingString("command"); // a command of an earlier run is not repeated
  }
  m_liveDelay = std::max(3, GetSettingInt("liveDelay", 10));
  m_timeShift = GetSettingBoolean("timeShift", true);
  m_numbering = GetSettingInt("channelNumbering", 0);
  m_playlistHours = std::max(1, GetSettingInt("playlistRefreshHours", 4));
  m_guideHours = std::max(1, GetSettingInt("guideRefreshHours", 12));
  m_guideDetails = GetSettingInt("guideDetails", 0);
  m_askDownloadTime = GetSettingBoolean("askDownloadTime", true);
  m_channelGroups = GetSettingBoolean("channelGroups", false);
  m_recorderOptions = ReadRecorderOptions();
  SetBackupServer(m_backupServer);
  m_guide.SetOptions(m_guideHours, m_guideDetails);
  m_archiveReader.SetPrefetch(PREFETCH_SEGMENTS[std::clamp(GetSettingInt("prefetch", 1), 0, 2)]);
  m_liveReader.SetBufferLimit(static_cast<size_t>(std::max(16, GetSettingInt("pauseBuffer", 64))) * 1024 * 1024);
}

Recorder::Options Client::ReadRecorderOptions()
{
  using namespace kodi::addon;
  Recorder::Options options;
  if (GetSettingBoolean("downloadWindow", false))
  {
    options.windowFrom = GetSettingInt("downloadFrom", 2);
    options.windowTo = GetSettingInt("downloadTo", 7);
  }
  options.subfolders = GetSettingInt("recordingSubfolders", 0);
  options.naming = GetSettingInt("recordingNaming", 0);
  options.keepDays = GetSettingInt("recordingKeepDays", 0);
  options.reserve = static_cast<int64_t>(std::max(50, GetSettingInt("minFreeSpace", 200))) * 1024 * 1024;
  options.notifyDone = GetSettingBoolean("notifyRecorded", true);
  return options;
}

ADDON_STATUS Client::ApplySetting(const std::string& name, const kodi::addon::CSettingValue& value)
{
  using namespace kodi::addon;
  if (name == "playlistSource" || name == "playlist" || name == "playlistUrl")
  {
    const std::string path = GetSettingString(GetSettingInt("playlistSource", 0) == 1 ? "playlistUrl" : "playlist");
    std::lock_guard<std::mutex> lock(m_mutex);
    if (path != m_playlistPath)
    {
      m_playlistPath = path;
      m_playlistDue = m_playlistNotify = m_wake = true;
    }
  }
  else if (name == "channelGroups")
  {
    if (value.GetBoolean() != m_channelGroups)
      return ADDON_STATUS_NEED_RESTART;
  }
  else if (name == "groups")
  {
    std::vector<std::string> groups = SplitGroups(value.GetString());
    std::lock_guard<std::mutex> lock(m_mutex);
    if (groups != m_groupFilter)
    {
      m_groupFilter = std::move(groups);
      m_filterChanged = m_wake = true;
    }
  }
  else if (name == "channelNumbering")
  {
    if (value.GetInt() != m_numbering.exchange(value.GetInt()))
    {
      std::lock_guard<std::mutex> lock(m_mutex);
      m_filterChanged = m_wake = true;
    }
  }
  else if (name == "playlistRefreshHours" || name == "guideRefreshHours")
  {
    std::atomic<int>& hours = name == "guideRefreshHours" ? m_guideHours : m_playlistHours;
    if (std::max(1, value.GetInt()) != hours.exchange(std::max(1, value.GetInt())))
    {
      m_guide.SetOptions(m_guideHours, m_guideDetails);
      Wake();
    }
  }
  else if (name == "guideUrl")
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (value.GetString() != m_guideUrl)
    {
      m_guideUrl = value.GetString();
      m_guideReread = m_wake = true;
    }
  }
  else if (name == "guideDetails")
  {
    if (value.GetInt() != m_guideDetails.exchange(value.GetInt()))
    {
      m_guide.SetOptions(m_guideHours, m_guideDetails);
      std::lock_guard<std::mutex> lock(m_mutex);
      m_guideReread = m_wake = true;
    }
  }
  else if (name == "backupServer")
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (value.GetString() != m_backupServer)
    {
      m_backupServer = value.GetString();
      SetBackupServer(m_backupServer);
    }
  }
  else if (name == "liveDelay")
    m_liveDelay = std::max(3, value.GetInt());
  else if (name == "timeShift")
    m_timeShift = value.GetBoolean();
  else if (name == "prefetch")
    m_archiveReader.SetPrefetch(PREFETCH_SEGMENTS[std::clamp(value.GetInt(), 0, 2)]);
  else if (name == "pauseBuffer")
    m_liveReader.SetBufferLimit(static_cast<size_t>(std::max(16, value.GetInt())) * 1024 * 1024);
  else if (name == "recordingFolder")
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_recordingFolder = value.GetString();
  }
  else if (name == "askDownloadTime")
    m_askDownloadTime = value.GetBoolean();
  else if (name == "downloadWindow" || name == "downloadFrom" || name == "downloadTo" ||
           name == "recordingSubfolders" || name == "recordingNaming" || name == "recordingKeepDays" ||
           name == "minFreeSpace" || name == "notifyRecorded")
  {
    const Recorder::Options options = ReadRecorderOptions();
    bool changed;
    {
      std::lock_guard<std::mutex> lock(m_mutex);
      changed = options != m_recorderOptions;
      m_recorderOptions = options;
    }
    if (changed)
      m_recorder->SetOptions(options);
  }
  else if (name == "command")
  {
    // "<action> <time>": the time makes every press a new value
    {
      std::lock_guard<std::mutex> lock(m_mutex);
      if (value.GetString() == m_lastCommand)
        return ADDON_STATUS_OK;
      m_lastCommand = value.GetString();
    }
    RunCommand(value.GetString().substr(0, value.GetString().find(' ')));
  }
  m_stopCondition.notify_all(); // the refresh thread reads the flags set above
  return ADDON_STATUS_OK;
}

void Client::Wake()
{
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_wake = true;
  }
  m_stopCondition.notify_all();
}

void Client::RunCommand(const std::string& action)
{
  kodi::Log(ADDON_LOG_INFO, "Client - %s", action.c_str());
  if (action == "refresh_playlist")
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_playlistDue = m_playlistNotify = true;
  }
  else if (action == "refresh_guide")
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_guideDue = true;
  }
  else if (action == "status")
    StartTool([this] { ShowStatus(); });
  else if (action == "test_connection")
    StartTool([this] { TestConnection(); });
  else if (action == "choose_groups")
    StartTool([this] { ChooseGroups(); });
  Wake();
}

void Client::StartTool(std::function<void()> tool)
{
  if (m_toolRunning)
    return; // its dialog is open
  if (m_toolThread.joinable())
    m_toolThread.join();
  m_toolRunning = true;
  m_toolThread = std::thread(
      [this, tool]
      {
        tool();
        m_toolRunning = false;
      });
}

std::string Client::PlaylistPath()
{
  std::lock_guard<std::mutex> lock(m_mutex);
  return m_playlistPath;
}

std::string Client::GuideUrl()
{
  std::lock_guard<std::mutex> lock(m_mutex);
  // an Xtream account without a guide URL of its own uses the panel's XMLTV
  if (m_guideUrl.empty())
    return XtreamGuideUrl();
  return m_guideUrl;
}

std::string Client::RecordingFolder()
{
  std::lock_guard<std::mutex> lock(m_mutex);
  return m_recordingFolder;
}

bool Client::ApplyChannelFilter()
{
  std::lock_guard<std::mutex> lock(m_mutex);
  std::vector<Channel> shown;
  for (const Channel& channel : m_allChannels)
  {
    // a channel without a group is always shown
    bool wanted = m_groupFilter.empty() || channel.groups.empty();
    for (const std::string& group : channel.groups)
      wanted = wanted || std::find(m_groupFilter.begin(), m_groupFilter.end(), group) != m_groupFilter.end();
    if (!wanted)
      continue;
    shown.push_back(channel);
    if (m_numbering == 1)
      shown.back().number = static_cast<int>(shown.size());
  }
  if (shown == m_channels)
    return false;
  m_channels = std::move(shown);
  return true;
}

/***************************************************************************
 * Tools (the buttons of the settings)
 **************************************************************************/

void Client::ShowStatus()
{
  std::string text = "Notoco TV " STR(NOTOCO_VERSION) "\n\n";
  size_t shown;
  size_t all;
  std::string playing;
  std::string server;
  std::deque<SlowOpen> slow;
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    shown = m_channels.size();
    all = m_allChannels.size();
    playing = m_playing;
    slow = m_slowOpens;
    if (!m_allChannels.empty())
      server = ActiveServer(m_allChannels.front().url);
  }
  text += Format(30135, shown, all, GroupNames(true).size()) + "\n";
  const Guide::Stats guide = m_guide.GetStats();
  text += Format(30136, guide.channels, guide.programmes, LocalClock(guide.loadedAt).c_str(), guide.changed) + "\n";
  text += Format(30137, LocalClock(guide.fileTime).c_str()) + "\n";
  text += Format(30138, server.empty() ? "-" : server.c_str()) + "\n";
  text += Format(30139, playing.empty() ? Text(30140).c_str() : playing.c_str()) + "\n";
  const time_t next = m_recorder->NextDownload();
  text += Format(30141, m_recorder->GetRecordings().size(), m_recorder->GetTimers().size(),
                 next ? LocalClock(next).c_str() : "-") +
          "\n";
  const long long rss = ProcessMegabytes("VmRSS");
  if (rss > 0)
    text += Format(30142, rss, ProcessMegabytes("RssAnon")) + "\n";
  text +=
      Format(30153, guide.bytes / 1048576.0, (m_archiveReader.BufferBytes() + m_liveReader.BufferBytes()) / 1048576.0) +
      "\n";
  text += "\n" + Text(30143) + "\n";
  if (slow.empty())
    text += Text(30140) + "\n";
  for (auto entry = slow.rbegin(); entry != slow.rend(); ++entry)
    text += Format(30152, LocalClock(entry->at).c_str(), entry->channel.c_str(), entry->playlistMs, entry->segmentMs) +
            "\n";
  kodi::Log(ADDON_LOG_INFO, "Client - status:\n%s", text.c_str());
  kodi::gui::dialogs::TextViewer::Show(Text(30122), text);
}

void Client::TestConnection()
{
  if (m_streamOpen)
  {
    kodi::gui::dialogs::OK::ShowAndGetInput(Text(30120), Text(30129));
    return;
  }
  Channel channel;
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (const Channel& item : m_channels)
    {
      if (item.archiveDays > 0 && !ArchivePlaylistUrl(item.url, 0, 0).empty())
      {
        channel = item;
        break;
      }
    }
  }
  if (channel.url.empty())
  {
    kodi::gui::dialogs::OK::ShowAndGetInput(Text(30120), Text(30150));
    return;
  }
  using Clock = std::chrono::steady_clock;
  const auto milliseconds = [](Clock::time_point since)
  { return static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - since).count()); };
  const std::atomic<bool> stop{false};
  // the connection is the test's: downloads of recordings wait (one connection)
  m_recorder->SetTestActive(true);
  std::string text = Format(30145, channel.name.c_str()) + "\n";
  text += Format(30138, ActiveServer(channel.url).c_str()) + "\n";
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_backupServer.empty())
      text += Format(30151, m_backupServer.c_str()) + "\n";
  }
  text += "\n";

  std::vector<unsigned char> data;
  auto begin = Clock::now();
  const bool live = Download(channel.url, data, stop) && !data.empty();
  text += live ? Format(30146, milliseconds(begin)) : Format(30146, -1) + " " + Text(30149);
  text += "\n";

  data.clear();
  const time_t now = std::time(nullptr);
  const std::string archiveUrl = ArchivePlaylistUrl(channel.url, now - 60, 60);
  begin = Clock::now();
  std::vector<Segment> segments;
  double targetDuration = 0;
  const bool archive = Download(archiveUrl, data, stop) &&
                       ParsePlaylist(archiveUrl, std::string(data.begin(), data.end()), segments, targetDuration) &&
                       !segments.empty();
  text += archive ? Format(30147, milliseconds(begin)) : Format(30147, -1) + " " + Text(30149);
  text += "\n";

  if (archive && !m_streamOpen)
  {
    begin = Clock::now();
    kodi::vfs::CFile file;
    if (file.OpenFile(ServerUrl(segments.back().url), ADDON_READ_NO_CACHE))
    {
      std::vector<unsigned char> chunk(READ_CHUNK);
      int firstData = -1;
      size_t total = 0;
      ssize_t length;
      while (!m_streamOpen && (length = file.Read(chunk.data(), chunk.size())) > 0)
      {
        if (firstData < 0)
          firstData = milliseconds(begin);
        total += static_cast<size_t>(length);
      }
      const int whole = std::max(1, milliseconds(begin));
      text += Format(30148, firstData, whole, total / 1e6, total * 8.0 / 1e6 / (whole / 1000.0)) + "\n";
    }
    else
      text += Format(30148, -1, -1, 0.0, 0.0) + " " + Text(30149) + "\n";
  }
  m_recorder->SetTestActive(false);
  kodi::Log(ADDON_LOG_INFO, "Client - connection test:\n%s", text.c_str());
  kodi::gui::dialogs::TextViewer::Show(Text(30120), text);
}

void Client::ChooseGroups()
{
  const std::vector<std::string> groups = GroupNames(true);
  if (groups.empty())
  {
    kodi::gui::dialogs::OK::ShowAndGetInput(Text(30054), Text(30134));
    return;
  }
  std::vector<std::string> filter;
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    filter = m_groupFilter;
  }
  // all channels shown: a short list starts with every group ticked, a long one (an Xtream panel has
  // hundreds) with none, for the few wanted to be ticked
  const bool allTicked = filter.empty() && groups.size() <= 30;
  std::vector<kodi::gui::dialogs::SSelectionEntry> entries;
  for (const std::string& group : groups)
  {
    kodi::gui::dialogs::SSelectionEntry entry;
    entry.id = group;
    entry.name = group;
    entry.selected = allTicked || std::find(filter.begin(), filter.end(), group) != filter.end();
    entries.push_back(entry);
  }
  if (!kodi::gui::dialogs::Select::ShowMultiSelect(Text(30054), entries))
    return;
  std::string chosen;
  size_t count = 0;
  for (const auto& entry : entries)
  {
    if (!entry.selected)
      continue;
    chosen += (chosen.empty() ? "" : ";") + entry.id;
    ++count;
  }
  // every group (or none) chosen: all channels, and later new groups too
  if (count == entries.size() || count == 0)
    chosen.clear();
  // saved like any setting: ApplySetting("groups") shows the channels
  kodi::addon::SetSettingString("groups", chosen);
}

/***************************************************************************
 * Refresh thread
 **************************************************************************/

void Client::Refresh()
{
  using Clock = std::chrono::steady_clock;
  const auto started = Clock::now();
  bool guideFirst = !m_guideReady; // no guide copy: downloaded at once
  // the copy read at the start counts from its download: the next one is due when it is that old
  const time_t copyAge = m_guideReady ? std::max<time_t>(0, std::time(nullptr) - m_guide.GetStats().fileTime) : 0;
  auto lastGuide = started - std::chrono::seconds(copyAge);
  auto lastPlaylist = started;
  bool waitNotified = false; // "after playback stops" shown once
  while (!m_stop)
  {
    const auto now = Clock::now();
    bool download = guideFirst || now >= lastGuide + std::chrono::hours(m_guideHours);
    bool fromCopy = false; // the guide again from its copy, when it is recent
    bool notifyGuide = false;
    bool playlistDue;
    bool playlistNotify;
    bool filterChanged;
    std::string playlistPath;
    {
      std::lock_guard<std::mutex> lock(m_mutex);
      m_wake = false;
      if (m_windowChanged || m_guideReread)
        fromCopy = true; // Kodi's guide days or the guide setting changed
      m_windowChanged = m_guideReread = false;
      if (m_guideDue)
        download = notifyGuide = true;
      m_guideDue = false;
      playlistDue = m_playlistDue;
      playlistNotify = m_playlistNotify;
      filterChanged = m_filterChanged;
      m_filterChanged = false;
      playlistPath = m_playlistPath;
    }
    if (m_guide.ClockCorrected())
      fromCopy = true; // the clock is set now: the guide's days again

    bool channelsChanged = filterChanged && ApplyChannelFilter();
    PublishArchiveDays();
    const bool playlistTime = now >= lastPlaylist + std::chrono::hours(m_playlistHours);
    if ((playlistTime || playlistDue) && (!m_streamOpen || !IsRemote(playlistPath)))
    {
      lastPlaylist = now;
      {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_playlistDue = m_playlistNotify = false;
      }
      waitNotified = false;
      bool loaded = false;
      if (ReloadPlaylist(loaded))
        channelsChanged = true;
      PublishArchiveDays();
      if (playlistNotify)
      {
        std::lock_guard<std::mutex> lock(m_mutex);
        Notify(loaded ? Format(30124, static_cast<int>(m_channels.size())) : Text(30125),
               loaded ? QUEUE_INFO : QUEUE_ERROR);
      }
    }
    else if (playlistDue && playlistNotify && !waitNotified)
    {
      waitNotified = true;
      Notify(Text(30126));
    }
    if (channelsChanged)
    {
      kodi::Log(ADDON_LOG_INFO, "Client - the shown channels changed");
      TriggerChannelUpdate();
      if (m_channelGroups)
        TriggerChannelGroupsUpdate();
      fromCopy = true; // new channels need their guide, from the copy
    }

    if (download || fromCopy)
    {
      if (download)
      {
        lastGuide = now;
        guideFirst = false;
      }
      std::vector<Channel> channels;
      {
        std::lock_guard<std::mutex> lock(m_mutex);
        channels = m_channels;
      }
      // Kodi rewrites its guide database for every update: only the changed channels
      std::vector<int> changed;
      const bool loaded =
          m_guide.Load(GuideUrl(), channels, download ? Guide::Source::DOWNLOAD : Guide::Source::CACHE_FIRST, changed);
      if (loaded)
      {
        for (const int uid : changed)
          TriggerEpgUpdate(static_cast<unsigned int>(uid));
      }
      if (notifyGuide)
      {
        const Guide::Stats stats = m_guide.GetStats();
        Notify(loaded ? Format(30127, stats.programmes, changed.size()) : Text(30128),
               loaded ? QUEUE_INFO : QUEUE_ERROR);
      }
    }

    // a skipped list reload (a stream was playing) is tried again in ten minutes or after it
    const auto nextGuide = lastGuide + std::chrono::hours(m_guideHours);
    const auto nextPlaylist = lastPlaylist + std::chrono::hours(m_playlistHours);
    auto wake = std::min(nextGuide, std::max(nextPlaylist, Clock::now() + std::chrono::minutes(10)));
    if (m_guide.ClockUnsure())
      wake = std::min(wake, Clock::now() + std::chrono::minutes(1)); // waiting for the clock
    std::unique_lock<std::mutex> lock(m_mutex);
    // Kodi frees its player buffers but glibc keeps the memory (300 MB after an evening of TV)
    if (m_trimPending && m_streamOpen)
      m_trimPending = false; // a new stream: trimmed after it closes
    if (m_trimPending)
    {
      const auto trimAt = m_closedAt + std::chrono::seconds(TRIM_AFTER_SECONDS);
      if (Clock::now() >= trimAt)
      {
        m_trimPending = false;
        lock.unlock();
        ReleaseMemory();
        continue;
      }
      wake = std::min(wake, trimAt);
    }
    const bool trimWaiting = m_trimPending;
    m_stopCondition.wait_until(
        lock, wake,
        [this, trimWaiting] { return m_stop.load() || m_windowChanged || m_wake || (m_trimPending && !trimWaiting); });
  }
}

void Client::PublishArchiveDays()
{
  int days = 0;
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (const Channel& channel : m_allChannels)
      days = std::max(days, channel.archiveDays);
  }
  if (days == m_archiveDaysPublished)
    return;
  m_archiveDaysPublished = days;
  if (kodi::addon::GetSettingInt("archiveDays", 0) != days)
    kodi::addon::SetSettingInt("archiveDays", days);
}

bool Client::ReloadPlaylist(bool& loaded)
{
  std::vector<Channel> channels;
  const std::string path = PlaylistPath();
  loaded = !path.empty() && LoadPlaylist(path, channels);
  if (!loaded)
    return false; // the old list stays
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (channels == m_allChannels)
      return false;
    m_allChannels = std::move(channels);
  }
  kodi::Log(ADDON_LOG_INFO, "Client - the channel list changed");
  return ApplyChannelFilter();
}

void Client::WriteOpenedProgramme(int channelUid, time_t start)
{
  if (start == 0)
  {
    kodi::vfs::DeleteFile(OPENED_PROGRAMME_FILE);
    return;
  }
  Programme programme;
  const time_t duration = m_guide.Find(channelUid, start, programme) ? programme.end - programme.start : 0;
  // one line: "<channel uid>:<programme start> <duration> <written at>" (all seconds)
  char line[96];
  std::snprintf(line, sizeof(line), "%d:%lld %lld %lld\n", channelUid, static_cast<long long>(start),
                static_cast<long long>(duration), static_cast<long long>(std::time(nullptr)));
  kodi::vfs::CFile file;
  if (file.OpenFileForWrite(OPENED_PROGRAMME_FILE, true))
    file.Write(line, std::strlen(line));
}

bool Client::FindChannel(int uid, Channel& channel)
{
  std::lock_guard<std::mutex> lock(m_mutex);
  for (const Channel& item : m_allChannels)
  {
    if (item.uid == uid)
    {
      channel = item;
      return true;
    }
  }
  return false;
}

PVR_ERROR Client::GetCapabilities(kodi::addon::PVRCapabilities& capabilities)
{
  capabilities.SetSupportsTV(true);
  capabilities.SetSupportsChannelGroups(m_channelGroups);
  capabilities.SetSupportsEPG(true);
  capabilities.SetSupportsRecordings(true);
  capabilities.SetSupportsRecordingsDelete(true);
  capabilities.SetSupportsTimers(true);
  capabilities.SetHandlesInputStream(true);
  return PVR_ERROR_NO_ERROR;
}

PVR_ERROR Client::GetBackendName(std::string& name)
{
  name = "Notoco TV";
  return PVR_ERROR_NO_ERROR;
}

PVR_ERROR Client::GetBackendVersion(std::string& version)
{
  version = STR(NOTOCO_VERSION);
  return PVR_ERROR_NO_ERROR;
}

/***************************************************************************
 * Channels
 **************************************************************************/

std::vector<std::string> Client::GroupNames(bool all)
{
  std::vector<std::string> names;
  std::lock_guard<std::mutex> lock(m_mutex);
  for (const Channel& channel : all ? m_allChannels : m_channels)
  {
    for (const std::string& group : channel.groups)
    {
      if (std::find(names.begin(), names.end(), group) == names.end())
        names.push_back(group);
    }
  }
  return names;
}

PVR_ERROR Client::GetChannelGroupsAmount(int& amount)
{
  amount = m_channelGroups ? static_cast<int>(GroupNames().size()) : 0;
  return PVR_ERROR_NO_ERROR;
}

PVR_ERROR Client::GetChannelGroups(bool radio, kodi::addon::PVRChannelGroupsResultSet& results)
{
  if (radio || !m_channelGroups)
    return PVR_ERROR_NO_ERROR;
  unsigned int position = 0;
  for (const std::string& name : GroupNames())
  {
    kodi::addon::PVRChannelGroup group;
    group.SetGroupName(name);
    group.SetIsRadio(false);
    group.SetPosition(++position);
    results.Add(group);
  }
  return PVR_ERROR_NO_ERROR;
}

PVR_ERROR Client::GetChannelGroupMembers(const kodi::addon::PVRChannelGroup& group,
                                         kodi::addon::PVRChannelGroupMembersResultSet& results)
{
  std::lock_guard<std::mutex> lock(m_mutex);
  for (const Channel& channel : m_channels)
  {
    if (std::find(channel.groups.begin(), channel.groups.end(), group.GetGroupName()) == channel.groups.end())
      continue;
    kodi::addon::PVRChannelGroupMember member;
    member.SetGroupName(group.GetGroupName());
    member.SetChannelUniqueId(static_cast<unsigned int>(channel.uid));
    member.SetChannelNumber(static_cast<unsigned int>(channel.number));
    results.Add(member);
  }
  return PVR_ERROR_NO_ERROR;
}

PVR_ERROR Client::GetChannelsAmount(int& amount)
{
  std::lock_guard<std::mutex> lock(m_mutex);
  amount = static_cast<int>(m_channels.size());
  return PVR_ERROR_NO_ERROR;
}

PVR_ERROR Client::GetChannels(bool radio, kodi::addon::PVRChannelsResultSet& results)
{
  if (radio)
    return PVR_ERROR_NO_ERROR;
  std::lock_guard<std::mutex> lock(m_mutex);
  for (const Channel& item : m_channels)
  {
    kodi::addon::PVRChannel channel;
    channel.SetUniqueId(static_cast<unsigned int>(item.uid));
    channel.SetChannelNumber(static_cast<unsigned int>(item.number));
    channel.SetChannelName(item.name);
    channel.SetIconPath(item.logo);
    channel.SetIsRadio(false);
    results.Add(channel);
  }
  return PVR_ERROR_NO_ERROR;
}

#ifdef NOTOCO_PVR_API_8
PVR_ERROR Client::GetChannelStreamProperties(const kodi::addon::PVRChannel& channel,
                                             std::vector<kodi::addon::PVRStreamProperty>& properties)
#else
PVR_ERROR Client::GetChannelStreamProperties(const kodi::addon::PVRChannel& channel, PVR_SOURCE,
                                             std::vector<kodi::addon::PVRStreamProperty>& properties)
#endif
{
  // No stream URL: Kodi plays the channel through OpenLiveStream()/ReadLiveStream().
  // Kodi resolves a guide programme played as live twice (EPG_AS_LIVE, then DEFAULT): the
  // archive choice lives until OpenLiveStream(), not per call.
  std::lock_guard<std::mutex> lock(m_mutex);
  const bool archive = static_cast<int>(channel.GetUniqueId()) == m_archiveChannel;
  properties.emplace_back(PVR_STREAM_PROPERTY_MIMETYPE, "video/mp2t");
  properties.emplace_back(PVR_STREAM_PROPERTY_ISREALTIMESTREAM, archive ? "false" : "true");
  return PVR_ERROR_NO_ERROR;
}

/***************************************************************************
 * Guide and archive
 **************************************************************************/

PVR_ERROR Client::SetEPGMaxPastDays(int pastDays)
{
  m_guide.SetWindow(pastDays, EpgMaxFutureDays());
  ReloadGuideWindow();
  return PVR_ERROR_NO_ERROR;
}

PVR_ERROR Client::SetEPGMaxFutureDays(int futureDays)
{
  m_guide.SetWindow(EpgMaxPastDays(), futureDays);
  ReloadGuideWindow();
  return PVR_ERROR_NO_ERROR;
}

void Client::ReloadGuideWindow()
{
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_windowChanged = true;
  }
  m_stopCondition.notify_all();
}

PVR_ERROR Client::GetEPGForChannel(int channelUid, time_t start, time_t end, kodi::addon::PVREPGTagsResultSet& results)
{
  for (const Programme& programme : m_guide.Get(channelUid, start, end))
  {
    kodi::addon::PVREPGTag tag;
    tag.SetUniqueBroadcastId(static_cast<unsigned int>(programme.start));
    tag.SetUniqueChannelId(static_cast<unsigned int>(channelUid));
    tag.SetTitle(programme.title);
    tag.SetEpisodeName(programme.episodeName);
    tag.SetPlot(programme.plot);
    tag.SetStartTime(programme.start);
    tag.SetEndTime(programme.end);
    tag.SetIconPath(programme.icon);
    // the type gives the guide colour, the sub type keeps the guide's own text
    tag.SetGenreType(programme.genreType ? programme.genreType : EPG_GENRE_USE_STRING);
    tag.SetGenreSubType(EPG_GENRE_USE_STRING);
    tag.SetGenreDescription(programme.genre);
    tag.SetSeriesNumber(programme.season);
    tag.SetEpisodeNumber(programme.episode);
    tag.SetEpisodePartNumber(EPG_TAG_INVALID_SERIES_EPISODE);
    tag.SetYear(programme.year);
    tag.SetParentalRating(programme.parentalRating);
    tag.SetStarRating(programme.starRating);
    tag.SetCast(programme.cast);
    tag.SetDirector(programme.director);
    tag.SetFlags(programme.finale ? EPG_TAG_FLAG_IS_FINALE : EPG_TAG_FLAG_UNDEFINED);
    results.Add(tag);
  }
  return PVR_ERROR_NO_ERROR;
}

bool Client::InArchive(const kodi::addon::PVREPGTag& tag)
{
  Channel channel;
  const time_t now = std::time(nullptr);
  return FindChannel(static_cast<int>(tag.GetUniqueChannelId()), channel) && channel.archiveDays > 0 &&
         !ArchivePlaylistUrl(channel.url, 0, 0).empty() && tag.GetStartTime() < now &&
         tag.GetStartTime() > now - static_cast<time_t>(channel.archiveDays) * 86400;
}

PVR_ERROR Client::IsEPGTagPlayable(const kodi::addon::PVREPGTag& tag, bool& isPlayable)
{
  isPlayable = InArchive(tag);
  return PVR_ERROR_NO_ERROR;
}

PVR_ERROR Client::IsEPGTagRecordable(const kodi::addon::PVREPGTag& tag, bool& isRecordable)
{
  // Recordings come from the archive: past programmes still in it can be recorded too
  // (Kodi's own rule, without this, is "the programme has not ended yet").
  isRecordable = tag.GetEndTime() > std::time(nullptr) || InArchive(tag);
  return PVR_ERROR_NO_ERROR;
}

PVR_ERROR Client::GetEPGTagStreamProperties(const kodi::addon::PVREPGTag& tag,
                                            std::vector<kodi::addon::PVRStreamProperty>& properties)
{
  std::lock_guard<std::mutex> lock(m_mutex);
  m_archiveChannel = static_cast<int>(tag.GetUniqueChannelId());
  m_archiveFrom = tag.GetStartTime() - ARCHIVE_LEAD;
  m_archiveChosen = std::chrono::steady_clock::now();
  // played as the channel: Kodi's OSD, seek bar and the following programmes keep working
  properties.emplace_back(PVR_STREAM_PROPERTY_EPGPLAYBACKASLIVE, "true");
  return PVR_ERROR_NO_ERROR;
}

/***************************************************************************
 * Stream
 **************************************************************************/

bool Client::OpenLiveStream(const kodi::addon::PVRChannel& kodiChannel)
{
  Channel channel;
  if (!FindChannel(static_cast<int>(kodiChannel.GetUniqueId()), channel))
    return false;

  time_t archiveFrom = 0;
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_archiveChannel == channel.uid &&
        std::chrono::steady_clock::now() - m_archiveChosen < std::chrono::seconds(ARCHIVE_CHOICE_SECONDS))
      archiveFrom = m_archiveFrom;
    m_archiveChannel = 0;
  }

  // one connection: downloads of recordings stop, the other reader is closed first
  m_streamOpen = true;
  m_recorder->SetPlaybackActive(true);
  WriteOpenedProgramme(channel.uid, archiveFrom);
  m_xtreamArchive.Close();
  m_xtreamFile = false;
  m_live = archiveFrom == 0;
  m_archive = true;
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_playing = channel.name;
  }
  // an open over a second is kept for the status of the settings
  const auto noteOpen = [this, &channel]
  {
    const int playlistMs = m_archiveReader.OpenPlaylistMs();
    const int segmentMs = m_archiveReader.OpenSegmentMs();
    if (playlistMs + segmentMs < 1000)
      return;
    std::lock_guard<std::mutex> lock(m_mutex);
    m_slowOpens.push_back({std::time(nullptr), channel.name, playlistMs, segmentMs});
    if (m_slowOpens.size() > MAX_SLOW_OPENS)
      m_slowOpens.pop_front();
  };
  if (!m_live)
  {
    m_liveReader.Close();
    kodi::Log(ADDON_LOG_INFO, "Client - archive of %s from %lld", channel.name.c_str(),
              static_cast<long long>(archiveFrom));
    if (XtreamActive())
    {
      m_archiveReader.Close();
      m_xtreamFile = m_xtreamArchive.Open(channel.url, archiveFrom);
      return m_xtreamFile;
    }
    const bool opened = m_archiveReader.Open(channel.url, archiveFrom);
    noteOpen();
    return opened;
  }
  // live TV from the archive (time shift); a channel without one, time shift off or a failure
  // plays the live list
  m_liveReader.Close();
  if (m_timeShift && channel.archiveDays > 0 && !ArchivePlaylistUrl(channel.url, 0, 0).empty())
  {
    const bool opened = m_archiveReader.OpenLive(channel.url, m_liveDelay);
    noteOpen();
    if (opened)
    {
      kodi::Log(ADDON_LOG_INFO, "Client - live %s with time shift", channel.name.c_str());
      return true;
    }
  }
  m_archiveReader.Close();
  m_archive = false;
  kodi::Log(ADDON_LOG_INFO, "Client - live %s", channel.name.c_str());
  return m_liveReader.Open(channel.url);
}

void Client::CloseLiveStream()
{
  m_liveReader.Close();
  m_archiveReader.Close();
  m_xtreamArchive.Close();
  m_xtreamFile = false;
  m_recorder->SetPlaybackActive(false);
  m_streamOpen = false;
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_playing.clear();
    m_trimPending = true;
    m_closedAt = std::chrono::steady_clock::now();
  }
  m_stopCondition.notify_all();
}

int Client::ReadLiveStream(unsigned char* buffer, unsigned int size)
{
  if (m_xtreamFile)
    return m_xtreamArchive.Read(buffer, size);
  return m_archive ? m_archiveReader.Read(buffer, size) : m_liveReader.Read(buffer, size);
}

int64_t Client::SeekLiveStream(int64_t position, int whence)
{
  if (m_xtreamFile)
    return m_xtreamArchive.Seek(position, whence);
  return m_archive ? m_archiveReader.Seek(position, whence) : -1;
}

int64_t Client::LengthLiveStream()
{
  if (m_xtreamFile)
    return m_xtreamArchive.Length();
  return m_archive ? m_archiveReader.Length() : -1;
}

PVR_ERROR Client::GetSignalStatus(int channelUid, kodi::addon::PVRSignalStatus& status)
{
  // Kodi's stream information (the player info dialog): server, delay, bitrate, download speed
  Channel channel;
  if (!FindChannel(channelUid, channel))
    return PVR_ERROR_INVALID_PARAMETERS;
  status.SetServiceName(channel.name);
  status.SetProviderName("Notoco TV");
  status.SetAdapterName(ActiveServer(channel.url));
  if (!m_archive)
  {
    status.SetAdapterStatus(kodi::addon::GetLocalizedString(30033));
    return PVR_ERROR_NO_ERROR;
  }
  ArchiveReader::Status reader;
  if (!m_archiveReader.GetStatus(reader))
    return PVR_ERROR_NO_ERROR;
  char text[128];
  if (!m_live)
    std::snprintf(text, sizeof(text), "%s", kodi::addon::GetLocalizedString(30032).c_str());
  else if (reader.behindSeconds < 60)
    std::snprintf(text, sizeof(text), "%s", kodi::addon::GetLocalizedString(30030).c_str());
  else
    std::snprintf(text, sizeof(text), kodi::addon::GetLocalizedString(30031).c_str(), reader.behindSeconds / 3600,
                  reader.behindSeconds / 60 % 60, reader.behindSeconds % 60);
  status.SetAdapterStatus(text);
  if (reader.bitrate > 0)
  {
    std::snprintf(text, sizeof(text), "%.1f Mbit/s, %s %.0f Mbit/s", reader.bitrate / 1e6,
                  kodi::addon::GetLocalizedString(30034).c_str(), reader.downloadRate / 1e6);
    status.SetMuxName(text);
    // the signal bar: download speed against the stream, full at five times faster
    status.SetSignal(static_cast<int>(std::min(1.0, reader.downloadRate / reader.bitrate / 5.0) * 0xFFFF));
  }
  return PVR_ERROR_NO_ERROR;
}

PVR_ERROR Client::GetStreamTimes(kodi::addon::PVRStreamTimes& times)
{
  // the real UTC time of the stream start: the OSD shows the programme actually playing
  time_t start;
  int64_t end;
  if (m_xtreamFile)
    m_xtreamArchive.GetTimes(start, end);
  else if (!(m_archive ? m_archiveReader.GetTimes(start, end) : m_liveReader.GetTimes(start, end)))
    return PVR_ERROR_NOT_IMPLEMENTED;
  times.SetStartTime(start);
  times.SetPTSStart(0);
  times.SetPTSBegin(0);
  times.SetPTSEnd(end);
  return PVR_ERROR_NO_ERROR;
}

/***************************************************************************
 * Recordings
 **************************************************************************/

PVR_ERROR Client::GetDriveSpace(uint64_t& total, uint64_t& used)
{
  // the recording folder's disk (Kodi's backend information), in KiB
  uint64_t capacity = 0;
  uint64_t free = 0;
  uint64_t available = 0;
  const std::string folder = RecordingFolder();
  if (folder.empty() || !kodi::vfs::GetDiskSpace(folder, capacity, free, available) || capacity == 0)
    return PVR_ERROR_NOT_IMPLEMENTED;
  total = capacity / 1024;
  used = (capacity - available) / 1024;
  return PVR_ERROR_NO_ERROR;
}

PVR_ERROR Client::GetRecordingsAmount(bool deleted, int& amount)
{
  amount = deleted ? 0 : static_cast<int>(m_recorder->GetRecordings().size());
  return PVR_ERROR_NO_ERROR;
}

PVR_ERROR Client::GetRecordings(bool deleted, kodi::addon::PVRRecordingsResultSet& results)
{
  if (deleted)
    return PVR_ERROR_NO_ERROR;
  for (const RecorderRecording& item : m_recorder->GetRecordings())
  {
    kodi::addon::PVRRecording recording;
    recording.SetRecordingId(item.id);
    recording.SetTitle(item.title);
    recording.SetEpisodeName(item.episodeName);
    recording.SetPlot(item.plot);
    recording.SetIconPath(item.icon);
    recording.SetThumbnailPath(item.icon);
    recording.SetGenreType(item.genreType ? item.genreType : EPG_GENRE_USE_STRING);
    recording.SetGenreSubType(EPG_GENRE_USE_STRING);
    recording.SetGenreDescription(item.genre);
    recording.SetYear(item.year);
    recording.SetSeriesNumber(item.season);
    recording.SetEpisodeNumber(item.episode);
    recording.SetSizeInBytes(item.size);
    recording.SetChannelName(item.channelName);
    recording.SetChannelUid(item.channelUid);
    recording.SetChannelType(PVR_RECORDING_CHANNEL_TYPE_TV);
    recording.SetRecordingTime(item.start);
    recording.SetDuration(item.duration);
    results.Add(recording);
  }
  return PVR_ERROR_NO_ERROR;
}

PVR_ERROR Client::GetRecordingStreamProperties(const kodi::addon::PVRRecording& recording,
                                               std::vector<kodi::addon::PVRStreamProperty>& properties)
{
  const std::string file = m_recorder->GetRecordingFile(recording.GetRecordingId());
  if (file.empty())
    return PVR_ERROR_SERVER_ERROR;
  properties.emplace_back(PVR_STREAM_PROPERTY_STREAMURL, file);
  properties.emplace_back(PVR_STREAM_PROPERTY_MIMETYPE, file.size() > 4 && file.compare(file.size() - 4, 4, ".mp4") == 0
                                                            ? "video/mp4"
                                                            : "video/mp2t");
  properties.emplace_back(PVR_STREAM_PROPERTY_ISREALTIMESTREAM, "false");
  return PVR_ERROR_NO_ERROR;
}

PVR_ERROR Client::DeleteRecording(const kodi::addon::PVRRecording& recording)
{
  return m_recorder->DeleteRecording(recording.GetRecordingId()) ? PVR_ERROR_NO_ERROR : PVR_ERROR_FAILED;
}

/***************************************************************************
 * Timers: recordings from the archive after the programme (see Recorder.h)
 **************************************************************************/

PVR_ERROR Client::GetTimerTypes(std::vector<kodi::addon::PVRTimerType>& types)
{
  const uint64_t common = PVR_TIMER_TYPE_SUPPORTS_CHANNELS | PVR_TIMER_TYPE_SUPPORTS_START_TIME |
                          PVR_TIMER_TYPE_SUPPORTS_END_TIME | PVR_TIMER_TYPE_SUPPORTS_START_MARGIN |
                          PVR_TIMER_TYPE_SUPPORTS_END_MARGIN;
  kodi::addon::PVRTimerType manual;
  manual.SetId(TIMER_MANUAL);
  manual.SetAttributes(PVR_TIMER_TYPE_IS_MANUAL | common);
  manual.SetDescription(kodi::addon::GetLocalizedString(30011));
  types.emplace_back(manual);

  kodi::addon::PVRTimerType guide;
  guide.SetId(TIMER_GUIDE);
  guide.SetAttributes(PVR_TIMER_TYPE_REQUIRES_EPG_TAG_ON_CREATE | common);
  guide.SetDescription(kodi::addon::GetLocalizedString(30010));
  types.emplace_back(guide);
  return PVR_ERROR_NO_ERROR;
}

PVR_ERROR Client::GetTimersAmount(int& amount)
{
  amount = static_cast<int>(m_recorder->GetTimers().size());
  return PVR_ERROR_NO_ERROR;
}

PVR_ERROR Client::GetTimers(kodi::addon::PVRTimersResultSet& results)
{
  for (const RecorderTimer& item : m_recorder->GetTimers())
  {
    kodi::addon::PVRTimer timer;
    timer.SetClientIndex(item.id);
    timer.SetTimerType(item.type);
    timer.SetClientChannelUid(item.channelUid);
    timer.SetTitle(item.title);
    timer.SetSummary(item.plot);
    timer.SetStartTime(item.start);
    timer.SetEndTime(item.end);
    timer.SetMarginStart(item.marginStart);
    timer.SetMarginEnd(item.marginEnd);
    timer.SetEPGUid(item.epgUid);
    timer.SetState(!item.error.empty() ? PVR_TIMER_STATE_ERROR
                   : item.recording    ? PVR_TIMER_STATE_RECORDING
                                       : PVR_TIMER_STATE_SCHEDULED);
    results.Add(timer);
  }
  return PVR_ERROR_NO_ERROR;
}

RecorderTimer Client::ToRecorderTimer(const kodi::addon::PVRTimer& timer)
{
  RecorderTimer item;
  item.id = timer.GetClientIndex();
  item.type = timer.GetTimerType();
  item.channelUid = timer.GetClientChannelUid();
  item.title = timer.GetTitle();
  item.plot = timer.GetSummary();
  item.start = timer.GetStartTime();
  item.end = timer.GetEndTime();
  item.marginStart = timer.GetMarginStart();
  item.marginEnd = timer.GetMarginEnd();
  item.epgUid = timer.GetEPGUid();
  Channel channel;
  if (FindChannel(item.channelUid, channel))
  {
    item.channelName = channel.name;
    if (item.title.empty())
      item.title = channel.name;
  }
  // a programme from the guide (its id is its start): episode, genre and picture for the recording
  Programme programme;
  if (item.epgUid > 0 && m_guide.Find(item.channelUid, static_cast<time_t>(item.epgUid), programme))
  {
    item.episodeName = programme.episodeName;
    item.genre = programme.genre;
    item.genreType = programme.genreType;
    item.icon = programme.icon;
    item.year = programme.year;
    item.season = programme.season;
    item.episode = programme.episode;
    if (item.plot.empty())
      item.plot = programme.plot;
  }
  return item;
}

PVR_ERROR Client::AddTimer(const kodi::addon::PVRTimer& timer)
{
  RecorderTimer item = ToRecorderTimer(timer);
  if (item.channelName.empty())
    return PVR_ERROR_INVALID_PARAMETERS;
  // decided in the question below; without it, as soon as the archive has it (or at the download hours)
  item.downloadAt = m_askDownloadTime ? -1 : 0;
  const unsigned int id = m_recorder->AddTimer(item);
  if (!m_askDownloadTime)
    return PVR_ERROR_NO_ERROR;
  const time_t programmeEnd = item.end + static_cast<time_t>(item.marginEnd) * 60;
  // Kodi waits for AddTimer(): the question runs on its own thread
  if (m_askThread.joinable())
    m_askThread.join();
  m_askThread = std::thread([this, id, programmeEnd] { AskDownloadTime(id, programmeEnd); });
  return PVR_ERROR_NO_ERROR;
}

void Client::AskDownloadTime(unsigned int timerId, time_t programmeEnd)
{
  const bool ended = programmeEnd < std::time(nullptr);
  const std::vector<std::string> choices = {kodi::addon::GetLocalizedString(ended ? 30013 : 30014),
                                            kodi::addon::GetLocalizedString(30015)};
  time_t downloadAt = 0;
  if (kodi::gui::dialogs::Select::Show(kodi::addon::GetLocalizedString(30012), choices, 0) == 1)
  {
    // the next such time of day (today or tomorrow), not before the programme is in the archive
    const time_t now = std::time(nullptr);
    std::tm chosen{};
    localtime_r(&now, &chosen);
    chosen.tm_hour = 3;
    chosen.tm_min = 0;
    if (kodi::gui::dialogs::Numeric::ShowAndGetTime(chosen, kodi::addon::GetLocalizedString(30015)))
    {
      std::tm parts{};
      localtime_r(&now, &parts);
      parts.tm_hour = chosen.tm_hour;
      parts.tm_min = chosen.tm_min;
      parts.tm_sec = 0;
      parts.tm_isdst = -1;
      downloadAt = std::mktime(&parts);
      while (downloadAt <= now || downloadAt < programmeEnd)
      {
        parts.tm_mday += 1;
        parts.tm_isdst = -1;
        downloadAt = std::mktime(&parts);
      }
    }
  }
  m_recorder->SetDownloadTime(timerId, downloadAt);
}

PVR_ERROR Client::UpdateTimer(const kodi::addon::PVRTimer& timer)
{
  return m_recorder->UpdateTimer(ToRecorderTimer(timer)) ? PVR_ERROR_NO_ERROR : PVR_ERROR_FAILED;
}

PVR_ERROR Client::DeleteTimer(const kodi::addon::PVRTimer& timer, bool)
{
  return m_recorder->DeleteTimer(timer.GetClientIndex()) ? PVR_ERROR_NO_ERROR : PVR_ERROR_FAILED;
}

} // namespace notoco
