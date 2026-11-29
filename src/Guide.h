/*
 *  XMLTV programme guide (plain or gzip), matched to the channels by tvg-id, else by name.
 *  A guide is large (epg.ovh/plar: 139 MB of XML for 790 channels) and a list uses a tenth of it:
 *  the file is unpacked and scanned piece by piece, and only the programmes of the list's channels
 *  are parsed. The download is kept in addon_data as it came (gzip), so the guide is there at once
 *  after a start and without network.
 */

#pragma once

#include "Playlist.h"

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

  bool operator==(const Programme& other) const
  {
    return start == other.start && end == other.end && title == other.title && episodeName == other.episodeName &&
           plot == other.plot && genre == other.genre && icon == other.icon;
  }
};

// Kodi's genre category of an XMLTV category text (Polish or English)
int GenreType(const std::string& genre);

class Guide
{
public:
  // downloads the guide (or reads the cached copy) and matches it to the channels; cacheFirst: a
  // copy younger than GUIDE_CACHE_HOURS is used without a download (a start, a changed list)
  // changed: the channels whose programmes differ from the last load (only they need Kodi's update)
  bool Load(const std::string& url, const std::vector<Channel>& channels, bool cacheFirst, std::vector<int>& changed);
  // programmes of a channel overlapping a time range
  std::vector<Programme> Get(int channelUid, time_t from, time_t to);
  // the programme of a channel starting at a time
  bool Find(int channelUid, time_t start, Programme& programme);

private:
  std::mutex m_mutex;
  std::map<int, std::vector<Programme>> m_programmes;
};

} // namespace notoco
