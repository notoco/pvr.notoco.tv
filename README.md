# Notoco TV (pvr.notoco.tv)

Kodi TV client for an IPTV list served by Flussonic (channels `.../mono.m3u8` with a DVR archive)
or for an Xtream Codes account.
It reads the streams itself, without an inputstream add-on, so a channel starts in about half a
second, and it keeps to one connection to the provider at a time.

CoreELEC (Kodi 22, and Kodi 21 Omega on Amlogic-ne 64-bit and Amlogic-ng 32-bit) and Android
(Kodi 22 and Kodi 21, arm64 and 32-bit arm).

## Features

- **Live TV with time shift**: live channels play from the archive a few seconds behind the
  broadcast, so pause has no limit and the part you watched can be rewound.
- **Archive**: guide programmes from the past play as one seekable file. Optionally a programme
  watched in part asks whether to play on from where it stopped.
- **Keys** in live TV and the archive (|<< and >>| on the remote, Prev/Next track on a keyboard):
  - live TV: |<< plays the running programme from its start (also Kodi's own |<< of the OSD or a
    touch screen), >>| goes back to the broadcast;
  - archive: the previous or next programme of the channel.
- **Recordings from the archive**: "Record" asks when to download the programme (now, right after
  it ends, or at a chosen time). The FFmpeg inside Kodi turns it into an .mp4 (no re-encoding, no
  extra add-on). The recording carries its
  episode, genre and poster. The add-on checks the free space first.
- **Backup server**: after three failed or slow requests the add-on switches to a second host, then
  goes back.
- **Guide**: genre colours from the XMLTV categories. The XMLTV file is unpacked and scanned piece
  by piece and only the list's channels are parsed (epg.ovh/plar.gz, 10 days: under 50 MB of memory
  instead of 600). A start reads a small copy with the list's channels only (about 0.3 s) without a
  download; a newer file is downloaded right after when the copy is older than the refresh time.
- **Channel list**: read again every 4 hours (when nothing plays), its groups optionally as Kodi's
  channel groups; only chosen groups can be shown.
- **Xtream Codes**: a `get.php` or `player_api.php` address with `username` and `password` as the
  list source reads the channels and groups from the panel's `player_api`, and the panel's XMLTV
  when no guide URL is set. Live TV with time shift, the archive (`/timeshift/`, one file with HTTP
  ranges, so a seek fetches only a little) and recordings work as with Flussonic. A big panel (tens of
  thousands of channels) needs *Channel groups to show*: Kodi builds a guide table per channel, so
  all channels make its first guide update take minutes; a list of over 30 groups starts unticked.
  A seek in the archive lands up to about a minute early (FFmpeg's search in the panel's file).
  The account's password is masked in the log.
- **Stream information** (Kodi's player process info): server, time shift, bitrate and download speed.
- **Settings without a restart** and a **Tools** category: refresh the list or the guide now, clear
  the resume positions, a timed connection test and an add-on status (memory, slow channel starts).

## Installation

1. Kodi: Settings → System → Add-ons → enable "Unknown sources".
2. Settings → File manager → Add source → `https://notoco.github.io/univ/`.
3. Add-ons → Install from zip file → that source → `repository.notoco.univ.zip`.
4. Install from repository → Notoco Univ Repo → PVR clients → Notoco TV.

Kodi picks the build for its platform (CoreELEC or Android) from the repository.

## Settings

Changes apply at once, without restarting the add-on (only *Channel groups from the list* restarts it,
Kodi reads that capability once). Options marked *advanced* show at Kodi's Advanced settings level.

**Channels**

| Setting | What it does |
| --- | --- |
| Channel list source | A file (local or network path) or a typed web address of the M3U list, or an Xtream `get.php`/`player_api.php` address with the login |
| Channel groups from the list | The `group-title` groups as Kodi's channel groups (off by default) |
| Channel groups to show | A multi-select of the list's groups; fewer channels = less memory, a faster guide. Channels without a group always show |
| Channel numbers *(advanced)* | From the list (`tvg-chno`) or 1, 2, 3… in order |
| Refresh the channel list every *(advanced)* | 1–24 h (4); never while a channel plays (one connection) |
| Backup server *(advanced)* | `host:port` used when the server from the list fails, empty = none |

**Programme guide**

| Setting | What it does |
| --- | --- |
| Programme guide (XMLTV) URL | Address or path, plain or .gz; `https://epg.ovh/plar.gz` has 8 days back for the archive |
| Refresh the guide every *(advanced)* | 1–24 h (12); Kodi gets only the channels that changed |
| Guide details *(advanced)* | All / without the cast / titles only (less memory) |
| Guide past days as the archive | Sets Kodi's guide past days to the longest archive of the list, so every archived programme can be chosen in the guide |

**Playback**

| Setting | What it does |
| --- | --- |
| Time shift | Live TV from the archive (pause, rewind); off = the plain live stream |
| Live delay | 3–30 s behind the broadcast, below about 8 s the picture may stop for a moment |
| Download ahead *(advanced)* | 2 / 3 / 5 segments (about 5 MB each) ahead of the picture |
| Pause buffer of channels without an archive *(advanced)* | 16–256 MB (64) |
| \|<< and >>\| keys in live TV | From the start of the programme / back to the broadcast; off = Kodi's own keys |
| Resume archive programmes | Remembers where a programme from the archive stopped (off by default) |
| Ask before resuming | Off = plays on at once, with a notification |
| Remember from, Keep positions for *(advanced)* | 1–15 minutes watched (1), 1–30 days (10) |

**Recordings**

| Setting | What it does |
| --- | --- |
| Recording folder | Where recordings are saved (local or network) |
| Ask when to download | Off = as soon as the programme is in the archive |
| Download only at set hours | From–to hour (for example 2:00–7:00); a timer with a time of its own ignores it |
| Subfolders | None / per channel / per title |
| File name *(advanced)* | `Title - episode (channel) date`, without the channel, or the date first |
| Delete recordings older than | 1–365 days, Never by default |
| Keep free on the disk *(advanced)* | 100–5000 MB (200) |
| Notify when a recording is ready | Errors are always shown |

**Tools** (buttons; the settings close and the action runs)

| Button | What it does |
| --- | --- |
| Refresh the channel list now | After playback stops when the list is the provider's |
| Download the guide now | Without the saved copy, a notification with the result |
| Clear resume positions | After a question |
| Connection test | Live playlist, archive playlist and one segment of the provider, timed (only while nothing plays) |
| Add-on status | Channels, guide, server, playback, recordings, Kodi's memory, the last slow channel starts |

The buttons send `NotifyAll(pvr.notoco.tv,<action>)`; `service.py` writes `<action> <time>` to the hidden
`command` setting and Kodi passes it to the add-on with its settings (a binary add-on hears nothing else).

## How it works

- **ArchiveReader**: the DVR archive as one virtual MPEG-TS file. Every segment gets a fixed-size
  slot, so Kodi's byte seeks map to time, and one thread downloads the segments around the read
  position. Near the broadcast the data goes out at the playback rate.
- **LiveReader**: the plain live list, for a channel without an archive.
- **Recorder**: timers and recordings from the archive.
- **Remux**: the .ts of a recording as .mp4 with the FFmpeg inside Kodi. The add-on has only
  FFmpeg's headers (`depends/common/ffmpeg`: 9.0.2 for Kodi 22, 6.0.1 for Kodi 21, the versions of
  Kodi's own depends) and looks the functions up in the running Kodi (`libavformat.so.<major>` on
  Linux, `libkodi.so` on Android). Kodi builds FFmpeg with few writers (CoreELEC has no `mp4`), so
  the first of `mp4`, `ipod`, `mov` that keeps the most streams writes it, with the `isom` brand.
  The add-on opens the files itself. A different FFmpeg version or a missing function: the .ts stays.
- **Guide**, **Playlist**: XMLTV and M3U parsers.
- **Xtream**: the panel's channels and server time offset from `player_api`, the archive and
  time-shift addresses, and **XtreamArchive**, the archive as one file read with HTTP ranges
  (a block cache for FFmpeg's seeks, a new connection after a failed request).
- **service.py**: writes a keymap for the |<< and >>| keys and handles them (Kodi reads keymaps
  only from its own folders). It also keeps the watched positions of archive programmes
  (`resume.json`); the add-on tells it which programme it opened (`opened.txt`).

## Build

Needs a Kodi source tree (`xbmc`, branch `Piers` for Kodi 22, `Omega` for Kodi 21) and a cross
compiler: `aarch64-linux-gnu` (`build/aarch64-toolchain.cmake`) or, for Amlogic-ng,
`arm-linux-gnueabihf` (`build/arm-ng-toolchain.cmake`). Android: the NDK (`ANDROID_NDK` in the environment) with
`build/android-arm64-toolchain.cmake` (or `build/android-armv7-toolchain.cmake` for 32-bit Kodi) and
`-DCORE_SYSTEM_NAME=android`. The PVR API version
comes from Kodi's headers.
`CMakeLists.txt` handles the Kodi 21 differences.

1. Add-on definition in Kodi's tree:
   `xbmc/cmake/addons/addons/pvr.notoco.tv/pvr.notoco.tv.txt` = `pvr.notoco.tv https://localhost/pvr.notoco.tv main`,
   `platforms.txt` = `all`.
2. Put this repository at `<prefix>/pvr.notoco.tv` and run:

```
cmake -S xbmc/cmake/addons -B build-notoco -DADDONS_TO_BUILD=pvr.notoco.tv \
  -DADDON_SRC_PREFIX=<prefix> -DCMAKE_TOOLCHAIN_FILE=<this repository>/build/aarch64-toolchain.cmake \
  -DADDON_DEPENDS_PATH=<build-notoco>/build/depends \
  -DCMAKE_INSTALL_PREFIX=<prefix>/install-notoco -DCMAKE_BUILD_TYPE=Release -DCORE_SYSTEM_NAME=linux
cmake --build build-notoco -j8
```

The library is built with `-fno-gnu-unique`. Disabling the add-on unloads it, so a new build loads
without restarting Kodi.

## Release

The packages live in [notoco/univ](https://github.com/notoco/univ), in a repository for each Kodi
version (dirs with minversion/maxversion in `repository.notoco.univ`):

| Folder in univ | Kodi | CoreELEC | Version |
| --- | --- | --- | --- |
| `kodi22/pvr.notoco.tv` | 22 (21.90.x), PVR API 9 | aarch64 | `x.y.z` |
| `kodi21/ne/pvr.notoco.tv` | 21 Omega, PVR API 8 | Amlogic-ne, aarch64 | `x.y.z` |
| `kodi21/ng/pvr.notoco.tv` | 21 Omega, PVR API 8 | Amlogic-ng, 32-bit arm | `x.y.z~ng` |
| `kodi22/android/pvr.notoco.tv` | 22 (21.90.x), PVR API 9 | Android arm64 | `x.y.z~android` |
| `kodi22/android32/pvr.notoco.tv` | 22 (21.90.x), PVR API 9 | Android 32-bit arm | `x.y.z~armv7` |
| `kodi21/android/pvr.notoco.tv` | 21 Omega, PVR API 8 | Android arm64 | `x.y.z~android` |
| `kodi21/android32/pvr.notoco.tv` | 21 Omega, PVR API 8 | Android 32-bit arm | `x.y.z~armv7` |

Copy `install-notoco/pvr.notoco.tv` (addon.xml, icon, resources, service.py,
`pvr.notoco.tv.so.<version>`) to its folder (for ng, add `~ng` to the add-on version, for Android
`~android` and `~armv7`: the suffix gives each zip its own name) and rebuild the repository indexes and zips.

On Linux the add-on is limited to CoreELEC in two ways:
- it imports `service.coreelec.settings`, which exists nowhere else;
- the 64-bit builds have `<platform>linux-aarch64</platform>`.

The Android builds have `<platform>android-aarch64</platform>` or `android-armv7` (32-bit Kodi, also
on many Android TV boxes), so only Android sees them, each its own.

Kodi on Amlogic-ng (armv8-a in 32-bit mode) has no `linux-armv7` platform tag, only `linux`. So
the ng build is also visible on a Kodi 21 Amlogic-ne box, but `~ng` makes its version lower, and ne
takes its own build. Release every variant with the same number.

## Code style

`.clang-format` (Kodi's add-on style, 120 columns), English comments, no one-letter names, and a
one-line comment for every function that is not part of Kodi's API.

## License

GPL-2.0-or-later, see [LICENSE.md](LICENSE.md).
