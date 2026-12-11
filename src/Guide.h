/*
 *  XMLTV programme guide (plain or gzip), matched to the channels by tvg-id, else by name.
 *  A guide is large (epg.ovh/plar: 139 MB of XML for 790 channels) and a list uses a tenth of it:
 *  the file is unpacked and scanned piece by piece, and only the programmes of the list's channels
 *  are parsed. The download is kept in addon_data as it came (gzip), so the guide is there at once
 *  after a start and without network. Each read of the whole file also writes the list's copy
 *  (.small: the list's channels only, every day and detail); a start reads that a few times faster.
 */

#pragma once

#include "Playlist.h"

#include <algorithm>
#include <atomic>
#include <ctime>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace notoco
{

struct Programme
{
  time_t start = 0;
  time_t end = 0;
  std::string title;
  std::string episodeName;
  std::string plot;
  std::string genre;
  int genreType = 0; // Kodi's EPG_EVENT_CONTENTMASK_* of the genre (the guide colours), 0 unknown
  std::string icon;
  std::string cast;     // actors' names, EPG_STRING_TOKEN_SEPARATOR between them
  std::string director; // the same
  int year = 0;
  int season = -1; // -1 unknown (EPG_TAG_INVALID_SERIES_EPISODE)
  int episode = -1;
  int parentalRating = 0; // age, 0 unknown or for everyone
  int starRating = 0;     // 0-10, 0 unknown
  bool finale = false;    // the last episode of a season ("-ost.")

  bool operator==(const Programme& other) const
  {
    return start == other.start && end == other.end && title == other.title && episodeName == other.episodeName &&
           plot == other.plot && genre == other.genre && icon == other.icon && cast == other.cast &&
           director == other.director && year == other.year && season == other.season && episode == other.episode &&
           parentalRating == other.parentalRating && starRating == other.starRating && finale == other.finale;
  }
};

// Kodi's genre category of an XMLTV category text (Polish or English)
int GenreType(const std::string& genre);

class Guide
{
public:
  // the guide matched to the channels; changed: the channels whose programmes differ from the
  // last load (only they need Kodi's update)
  //   CACHE_ONLY: the copy of any age, no network (the add-on's start; an old copy is downloaded again right after)
  //   CACHE_FIRST: a copy younger than the refresh time, else a download (a changed channel list)
  //   DOWNLOAD: a download, the last copy when it fails (every GUIDE_REFRESH_HOURS)
  enum class Source
  {
    CACHE_ONLY,
    CACHE_FIRST,
    DOWNLOAD
  };
  bool Load(const std::string& url, const std::vector<Channel>& channels, Source source, std::vector<int>& changed);
  // programmes of a channel overlapping a time range
  std::vector<Programme> Get(int channelUid, time_t from, time_t to);
  // the programme of a channel starting at a time
  bool Find(int channelUid, time_t start, Programme& programme);

  // Details: 0 all, 1 without the cast and director (the most memory), 2 titles only
  // cacheHours: a guide copy younger than this is reread without a download (the refresh time)
  void SetOptions(int cacheHours, int details)
  {
    m_cacheHours = std::max(1, cacheHours);
    m_details = details;
  }

  struct Stats
  {
    size_t channels = 0; // with a guide
    size_t programmes = 0;
    size_t changed = 0;  // in the last load
    size_t bytes = 0;    // the programmes in memory (about)
    time_t loadedAt = 0; // the last load
    time_t fileTime = 0; // the guide copy's download
  };
  Stats GetStats()
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_stats;
  }

  // the days of the guide Kodi shows (EPG_TIMEFRAME_UNLIMITED -1: all); used by the next Load()
  void SetWindow(int pastDays, int futureDays)
  {
    m_pastDays = pastDays;
    m_futureDays = futureDays;
  }

  // the last load had a clock earlier than this build or the guide copy (no time from the network
  // yet after a power cut): it kept every day; true once the clock is right, a load is due then
  bool ClockCorrected() const { return m_clockUnsure && std::time(nullptr) >= m_clockFloor; }
  bool ClockUnsure() const { return m_clockUnsure; }

private:
  std::atomic<bool> m_clockUnsure{false};
  std::atomic<time_t> m_clockFloor{0};
  time_t m_loadedFrom = 0; // the days of the last load (0: no limit), m_mutex
  time_t m_loadedTo = 0;
  std::atomic<int> m_cacheHours{12};
  std::atomic<int> m_details{0};
  Stats m_stats; // m_mutex
  std::atomic<int> m_pastDays{-1};
  std::atomic<int> m_futureDays{-1};
  std::mutex m_mutex;
  std::map<int, std::vector<Programme>> m_programmes;
};

} // namespace notoco
