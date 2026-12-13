/*
 *  Xtream Codes panels (get.php / player_api.php with a username and a password): the channel list
 *  from player_api (with the archive days, logos, groups and EPG ids), the panel's XMLTV guide, and
 *  the timeshift archive. The live and archive streams are plain HLS, so LiveReader and ArchiveReader
 *  read them unchanged; only the archive playlist URL and the segment names differ from Flussonic.
 *
 *  Xtream archive segments are named in the server's local time (YYYY-MM-DD:HH-MM), so the module
 *  reads the server's UTC offset once (from player_api) and converts the times with it.
 */

#pragma once

#include "Playlist.h"

#include <cstdint>
#include <ctime>
#include <deque>
#include <string>
#include <vector>

#include <kodi/Filesystem.h>

namespace notoco
{

// Xtream archive segments are a minute long and a minute is listed before it ends, but read only after.
// So live TV starts further back: one complete minute plays while the next one completes.
constexpr time_t XTREAM_LIVE_LOOKBACK = 300; // seconds of archive a live start chooses from
constexpr int XTREAM_LIVE_DELAY = 140;       // the played minute starts at least this long before now
// A panel builds a timeshift playlist in about 0.15 s per minute (3 hours: over a minute): a recording
// asks for its segments in pieces (its minute segments let it pause while a channel plays).
constexpr time_t XTREAM_PLAYLIST_SPAN = 15 * 60;

// Whether the archive minute starting at minuteStart (UTC) can be read at now.
bool XtreamMinuteReady(time_t minuteStart, time_t now);

// If listUrl is an Xtream account (a get.php/player_api URL with username and password), set the
// module up (read the server's time offset) and return true; otherwise clear it and return false.
bool XtreamDetect(const std::string& listUrl);

// Whether the last XtreamDetect found an Xtream account.
bool XtreamActive();

// The channels of the panel (player_api): URL, archive days, logo, groups, EPG id, number.
bool XtreamLoadChannels(std::vector<Channel>& channels);

// The panel's XMLTV guide URL, empty when no Xtream account is active.
std::string XtreamGuideUrl();

// The timeshift playlist URL of an Xtream live URL for a UTC range, empty for a non-Xtream URL.
std::string XtreamArchiveUrl(const std::string& liveUrl, time_t from, time_t seconds);

// UTC start from an Xtream archive segment name (.../YYYY-MM-DD:HH-MM.ts), false if it is not one.
bool XtreamSegmentTime(const std::string& url, time_t& start);

// An archive programme as one seekable file: the panel's timeshift .ts takes HTTP ranges, so Kodi's
// seeks (FFmpeg probes many positions) are small reads instead of whole minute segments (about 50 MB).
class ATTR_DLL_LOCAL XtreamArchive
{
public:
  // from the UTC time of an Xtream live URL, up to 4 hours or the newest complete minute
  bool Open(const std::string& liveUrl, time_t from);
  // bytes at the read position (-1 on an error)
  int Read(unsigned char* buffer, unsigned int size);
  // a position in the file (SEEK_SET, SEEK_CUR, SEEK_END)
  int64_t Seek(int64_t position, int whence);
  // the size of the file
  int64_t Length();
  // UTC start of the file (Kodi's time 0) and its length
  bool GetTimes(time_t& start, int64_t& endMicroseconds) const;
  void Close();

private:
  // a piece of the file read for a seek: FFmpeg's seek search reads many nearby positions (often
  // small steps back), served from memory instead of a new connection each
  struct Block
  {
    int64_t start = 0;
    std::vector<unsigned char> data;
  };

  // the connection at a position: a panel answers a new range now and then with 503, so a failed
  // request is repeated and at last the file is opened again (a fresh edge URL)
  bool Reposition(int64_t position, bool reopen);
  // bytes from the connection at its position, with Reposition on an error
  ssize_t ReadFile(unsigned char* buffer, size_t size);

  kodi::vfs::CFile m_file;
  std::string m_url;
  int64_t m_length = 0;
  int64_t m_position = 0;     // Kodi's read position
  int64_t m_filePosition = 0; // the connection's position (sequential reads stream from it)
  std::deque<Block> m_blocks; // newest first
  time_t m_start = 0;
  time_t m_end = 0;
};

} // namespace notoco
