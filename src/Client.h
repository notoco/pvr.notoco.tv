/*
 *  Notoco TV: a Kodi TV client for a Flussonic IPTV list (.../mono.m3u8 channels with a DVR
 *  archive). The add-on reads the streams itself (no inputstream add-on), so a channel switch
 *  takes a fraction of a second, the archive is seekable and programmes are recorded from it.
 */

#pragma once

#include "ArchiveReader.h"
#include "Guide.h"
#include "LiveReader.h"
#include "Playlist.h"
#include "Recorder.h"
#include "Xtream.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <kodi/addon-instance/PVR.h>

namespace notoco
{

class ATTR_DLL_LOCAL Client : public kodi::addon::CInstancePVRClient
{
public:
  explicit Client(const kodi::addon::IInstanceInfo& instance);
  ~Client() override;

  // Kodi passes every setting after each save of the settings: a changed one applies at once
  // (the next stream, the refresh thread); only the channel groups switch needs a restart.
  // "command" carries the buttons of the Tools category (from service.py).
  ADDON_STATUS ApplySetting(const std::string& name, const kodi::addon::CSettingValue& value);

  PVR_ERROR GetCapabilities(kodi::addon::PVRCapabilities& capabilities) override;
  PVR_ERROR GetBackendName(std::string& name) override;
  PVR_ERROR GetBackendVersion(std::string& version) override;

  PVR_ERROR GetChannelGroupsAmount(int& amount) override;
  PVR_ERROR GetChannelGroups(bool radio, kodi::addon::PVRChannelGroupsResultSet& results) override;
  PVR_ERROR GetChannelGroupMembers(const kodi::addon::PVRChannelGroup& group,
                                   kodi::addon::PVRChannelGroupMembersResultSet& results) override;

  PVR_ERROR GetChannelsAmount(int& amount) override;
  PVR_ERROR GetChannels(bool radio, kodi::addon::PVRChannelsResultSet& results) override;
#ifdef NOTOCO_PVR_API_8 // Kodi 21: no PVR_SOURCE
  PVR_ERROR GetChannelStreamProperties(const kodi::addon::PVRChannel& channel,
                                       std::vector<kodi::addon::PVRStreamProperty>& properties) override;
#else
  PVR_ERROR GetChannelStreamProperties(const kodi::addon::PVRChannel& channel, PVR_SOURCE source,
                                       std::vector<kodi::addon::PVRStreamProperty>& properties) override;
#endif

  PVR_ERROR SetEPGMaxPastDays(int pastDays) override;
  PVR_ERROR SetEPGMaxFutureDays(int futureDays) override;
  PVR_ERROR GetEPGForChannel(int channelUid, time_t start, time_t end,
                             kodi::addon::PVREPGTagsResultSet& results) override;
  PVR_ERROR IsEPGTagPlayable(const kodi::addon::PVREPGTag& tag, bool& isPlayable) override;
  PVR_ERROR IsEPGTagRecordable(const kodi::addon::PVREPGTag& tag, bool& isRecordable) override;
  PVR_ERROR GetEPGTagStreamProperties(const kodi::addon::PVREPGTag& tag,
                                      std::vector<kodi::addon::PVRStreamProperty>& properties) override;

  bool OpenLiveStream(const kodi::addon::PVRChannel& channel) override;
  void CloseLiveStream() override;
  int ReadLiveStream(unsigned char* buffer, unsigned int size) override;
  int64_t SeekLiveStream(int64_t position, int whence) override;
  int64_t LengthLiveStream() override;
  bool CanPauseStream() override { return true; }
  // Kodi's FFmpeg reads a seekable stream in blocks of this size (4 KB otherwise: 400 calls a
  // second); 64 KB like Tvheadend's default
  PVR_ERROR GetStreamReadChunkSize(int& chunksize) override
  {
    chunksize = 64 * 1024;
    return PVR_ERROR_NO_ERROR;
  }
  bool CanSeekStream() override { return m_archive; }
  bool IsRealTimeStream() override { return m_archive ? m_live && m_archiveReader.AtLiveEdge() : true; }
  PVR_ERROR GetStreamTimes(kodi::addon::PVRStreamTimes& times) override;
  PVR_ERROR GetSignalStatus(int channelUid, kodi::addon::PVRSignalStatus& status) override;

  PVR_ERROR GetDriveSpace(uint64_t& total, uint64_t& used) override;
  PVR_ERROR GetRecordingsAmount(bool deleted, int& amount) override;
  PVR_ERROR GetRecordings(bool deleted, kodi::addon::PVRRecordingsResultSet& results) override;
  PVR_ERROR GetRecordingStreamProperties(const kodi::addon::PVRRecording& recording,
                                         std::vector<kodi::addon::PVRStreamProperty>& properties) override;
  PVR_ERROR DeleteRecording(const kodi::addon::PVRRecording& recording) override;

  PVR_ERROR GetTimerTypes(std::vector<kodi::addon::PVRTimerType>& types) override;
  PVR_ERROR GetTimersAmount(int& amount) override;
  PVR_ERROR GetTimers(kodi::addon::PVRTimersResultSet& results) override;
  PVR_ERROR AddTimer(const kodi::addon::PVRTimer& timer) override;
  PVR_ERROR UpdateTimer(const kodi::addon::PVRTimer& timer) override;
  PVR_ERROR DeleteTimer(const kodi::addon::PVRTimer& timer, bool forceDelete) override;

private:
  // a copy of the channel with a unique id (also one hidden by the groups: its timers record)
  bool FindChannel(int uid, Channel& channel);
  // the settings read at the start
  void ReadSettings();
  // the recording options of the settings
  Recorder::Options ReadRecorderOptions();
  // the shown channels from the whole list: the chosen groups, the numbering; true when they changed
  bool ApplyChannelFilter();
  // the refresh thread wakes up for a changed setting or a command
  void Wake();
  // a button of the Tools category
  void RunCommand(const std::string& action);
  // a tool with a dialog on its own thread (one at a time)
  void StartTool(std::function<void()> tool);
  void ShowStatus();
  void TestConnection();
  void ChooseGroups();
  std::string PlaylistPath();
  std::string GuideUrl();
  std::string RecordingFolder();
  // the programme has started and is still in the channel's archive
  bool InArchive(const kodi::addon::PVREPGTag& tag);
  // Kodi's timer with the channel and the guide data of its programme
  RecorderTimer ToRecorderTimer(const kodi::addon::PVRTimer& timer);
  // the refresh thread: the channel list every PLAYLIST_REFRESH_HOURS, the guide every GUIDE_REFRESH_HOURS
  void Refresh();
  // Kodi's guide days changed: the refresh thread reads the guide copy again with them
  void ReloadGuideWindow();
  // the channel list again (not while a stream plays: the list may be the provider's); true when the
  // shown channels changed, loaded: the list was read
  bool ReloadPlaylist(bool& loaded);
  // the longest archive of the list in the hidden "archiveDays" setting: the service sets Kodi's
  // guide past days to it (the guideArchiveDays setting); written when it changes
  void PublishArchiveDays();
  // the groups of the shown channels (all: of the whole list) in their first order
  std::vector<std::string> GroupNames(bool all = false);
  // for service.py (resuming a programme): the archive programme just opened, removed for live TV
  void WriteOpenedProgramme(int channelUid, time_t start);
  // asks when the recording of a new timer is downloaded
  void AskDownloadTime(unsigned int timerId, time_t programmeEnd);

  // settings: the strings and the group filter under m_mutex, the rest atomic
  std::string m_playlistPath;
  std::string m_guideUrl;
  std::string m_recordingFolder;
  std::string m_backupServer;
  std::vector<std::string> m_groupFilter; // shown groups, empty: all
  std::atomic<int> m_liveDelay{10};
  std::atomic<bool> m_timeShift{true};
  std::atomic<int> m_numbering{0}; // 0 the list's tvg-chno, 1 in order
  std::atomic<int> m_playlistHours{4};
  std::atomic<int> m_guideHours{12};
  std::atomic<int> m_guideDetails{0};
  std::atomic<bool> m_askDownloadTime{true};
  Recorder::Options m_recorderOptions; // m_mutex
  bool m_channelGroups = false;        // Kodi reads the capabilities once: a change restarts the add-on
  std::string m_lastCommand;           // m_mutex

  // work for the refresh thread (m_mutex)
  bool m_wake = false;
  bool m_playlistDue = false; // read the list now (a new address or a button)
  bool m_playlistNotify = false;
  bool m_filterChanged = false; // groups or numbering: the shown channels again, no download
  bool m_guideDue = false;      // download the guide now (the button)
  bool m_guideReread = false;   // the guide again from its copy (a new address or detail level)

  // channel starts over a second, for the status (m_mutex)
  struct SlowOpen
  {
    time_t at = 0;
    std::string channel;
    int playlistMs = 0;
    int segmentMs = 0;
  };
  std::deque<SlowOpen> m_slowOpens;
  int m_archiveDaysPublished = -1; // the refresh thread only
  std::string m_playing;           // the channel playing, for the status (m_mutex)
  bool m_guideReady = false;       // the guide copy was read at the start
  std::atomic<bool> m_streamOpen{false};
  // a stream closed at m_closedAt: Kodi's freed memory is given back to the system TRIM_AFTER_SECONDS later
  bool m_trimPending = false;
  bool m_windowChanged = false; // Kodi's guide days changed (m_mutex)
  std::chrono::steady_clock::time_point m_closedAt;

  std::mutex m_mutex;
  std::vector<Channel> m_allChannels; // the whole list
  std::vector<Channel> m_channels;    // the shown ones
  Guide m_guide;

  // A programme from the guide plays as a channel stream (Kodi's "EPG as live"): the archive
  // start chosen for that channel waits here until Kodi opens the channel.
  int m_archiveChannel = 0;
  time_t m_archiveFrom = 0;
  std::chrono::steady_clock::time_point m_archiveChosen;

  bool m_archive = false; // read by the ArchiveReader: a programme from the guide or live TV
  bool m_live = false;    // live TV (with time shift when m_archive)
  LiveReader m_liveReader;
  ArchiveReader m_archiveReader;
  XtreamArchive m_xtreamArchive; // an Xtream archive programme: one seekable file
  bool m_xtreamFile = false;     // the programme plays from m_xtreamArchive
  std::unique_ptr<Recorder> m_recorder;

  std::thread m_refreshThread;
  std::thread m_askThread;
  std::thread m_toolThread;
  std::atomic<bool> m_toolRunning{false};
  std::atomic<bool> m_stop{false};
  std::condition_variable m_stopCondition;
};

} // namespace notoco
