/*
 *  Recordings as .mp4: the MPEG-TS of the archive rewritten as MP4 by the add-on itself, with
 *  the least of FFmpeg built in (see depends/common/ffmpeg), on every platform.
 */

#pragma once

#include <string>

namespace notoco
{

// A local MPEG-TS file as MP4 with its video and audio (no re-encoding, the index at the start);
// streams MP4 cannot hold (teletext, DVB subtitles) are left out. False, and no .mp4, on a failure.
bool RemuxToMp4(const std::string& ts, const std::string& mp4);

} // namespace notoco
