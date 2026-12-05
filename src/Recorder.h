/*
 *  Recordings made from the Flussonic archive.
 *
 *  A timer waits until its programme (with margins) is in the archive, then the DVR segments
 *  of that time range are downloaded into one MPEG-TS file in the folder set by the user.
 *  The provider allows one connection: downloads only run while no stream is played and
 *  pause between segments as soon as playback starts. Timers and finished recordings are
 *  kept in addon_data/pvr.notoco.tv/recorder.xml. The options (download hours, folders, file
 *  names, how long recordings are kept) come from the settings and apply at once.
 */

#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <ctime>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace notoco
{

struct RecorderTimer
{
  unsigned int id = 0;
  int channelUid = 0;
  std::string channelName;
  std::string title;
  std::string episodeName;
  std::string plot;
  std::string genre;
  int genreType = 0;
  std::string icon;
  int year = 0;
  int season = -1; // -1 unknown
  int episode = -1;
  time_t start = 0;
  time_t end = 0;
  unsigned int marginStart = 0; // minutes
  unsigned int marginEnd = 0;   // minutes
  unsigned int epgUid = 0;
  unsigned int type = 0;
  time_t downloadAt = 0; // 0 = as soon as the programme is in the archive, -1 = not decided yet
  bool recording = false;
  std::string error;
};

struct RecorderRecording
{
  std::string id;
  int channelUid = 0;
  std::string channelName;
  std::string title;
  std::string episodeName;
  std::string plot;
  std::string genre;
  int genreType = 0;
  std::string icon;
  int year = 0;
  int season = -1; // -1 unknown
  int episode = -1;
  time_t start = 0;
  int duration = 0;
  int64_t size = 0;
  std::string file;
};

class Recorder
{
public:
  struct Options
  {
    int windowFrom = -1;                 // hour of day downloads may start (-1: any time)
    int windowTo = -1;                   // hour they stop starting (the same as windowFrom: any time)
    int subfolders = 0;                  // 0 none, 1 per channel, 2 per title
    int naming = 0;                      // 0 "title - episode (channel) date", 1 without the channel, 2 date first
    int keepDays = 0;                    // recordings older than this are deleted (0: kept)
    int64_t reserve = 200 * 1024 * 1024; // free bytes left on the disk
    bool notifyDone = true;

    bool operator==(const Options& other) const
    {
      return windowFrom == other.windowFrom && windowTo == other.windowTo && subfolders == other.subfolders &&
             naming == other.naming && keepDays == other.keepDays && reserve == other.reserve &&
             notifyDone == other.notifyDone;
    }
    bool operator!=(const Options& other) const { return !(*this == other); }
  };

  struct Callbacks
  {
    std::function<std::string(int channelUid)> channelUrl; // live URL .../mono.m3u8?token=...
    std::function<std::string()> folder;                   // the user's recording folder
    std::function<void()> timersChanged;
    std::function<void()> recordingsChanged;
  };

  explicit Recorder(Callbacks callbacks);
  ~Recorder();

  // loads the saved state and starts the download thread
  void Start();
  // stops the download thread (a running download is repeated on the next start)
  void Stop();

  std::vector<RecorderTimer> GetTimers();
  // a new timer, its id
  unsigned int AddTimer(RecorderTimer timer);
  bool UpdateTimer(const RecorderTimer& timer);
  // removes a timer, a running download of it is cancelled
  bool DeleteTimer(unsigned int id);
  // when the archive of a timer is downloaded (0 as soon as possible)
  void SetDownloadTime(unsigned int id, time_t downloadAt);

  std::vector<RecorderRecording> GetRecordings();
  std::string GetRecordingFile(const std::string& id);
  // removes a recording and its file
  bool DeleteRecording(const std::string& id);

  // Playback owns the provider connection: downloads wait while it is active
  void SetPlaybackActive(bool active);
  // the connection test of the settings owns it too (apart from playback)
  void SetTestActive(bool active);
  void SetOptions(const Options& options);
  // the time the first waiting timer downloads (0: none)
  time_t NextDownload();

private:
  // the download thread: the first due timer
  void Run();
  // downloads the archive of a timer into a file, then the .mp4
  void Record(RecorderTimer timer);
  // waits until no stream plays (one connection), then marks a download
  bool WaitForConnection();
  // the marked download ended, playback may take the connection
  void EndDownload();
  // the hours of Options allow a download that has no time of its own
  bool InWindow(time_t now) const;
  // recordings older than Options::keepDays, with their files
  void DeleteOld();
  // the file of a timer's recording: folder, subfolder and name from the options
  std::string RecordingFile(const RecorderTimer& timer, std::string folder);
  // timers and recordings from recorder.xml
  void Load();
  // timers and recordings to recorder.xml (m_mutex held)
  void Save();

  Callbacks m_callbacks;
  std::string m_stateFile;

  std::thread m_thread;
  std::atomic<bool> m_stop{false};
  std::mutex m_mutex;
  std::condition_variable m_condition;

  std::vector<RecorderTimer> m_timers;
  std::vector<RecorderRecording> m_recordings;
  unsigned int m_nextTimerId = 1;
  unsigned int m_cancelTimer = 0; // the timer being recorded was deleted

  Options m_options; // m_mutex
  bool m_playback = false;
  bool m_testing = false;
  bool m_downloading = false;
  std::chrono::steady_clock::time_point m_lastCleanup;
  std::chrono::steady_clock::time_point m_playbackEnded;
};

} // namespace notoco
