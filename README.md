# Notoco TV (pvr.notoco.tv)

Kodi TV client for an IPTV list served by Flussonic (channels `.../mono.m3u8` with a DVR archive).
It reads the streams itself, without an inputstream add-on, so a channel starts in about half a
second, and it keeps to one connection to the provider at a time.

CoreELEC only: Kodi 22, and Kodi 21 Omega on Amlogic-ne (64-bit) and Amlogic-ng (32-bit).

## Features

- **Live TV with time shift**: live channels play from the archive a few seconds behind the
  broadcast, so pause has no limit and the part you watched can be rewound.
- **Archive**: guide programmes from the past play as one seekable file. Optionally a programme
  watched in part asks whether to play on from where it stopped.
- **Keys** in live TV and the archive (|<< and >>| on the remote, Prev/Next track on a keyboard):
  - live TV: |<< plays the running programme from its start, >>| goes back to the broadcast;
  - archive: the previous or next programme of the channel.
- **Recordings from the archive**: "Record" asks when to download the programme (now, right after
  it ends, or at a chosen time). FFmpeg Tools turns it into an .mp4. The recording carries its
  episode, genre and poster. The add-on checks the free space first.
- **Backup server**: after three failed or slow requests the add-on switches to a second host, then
  goes back.
- **Guide**: genre colours from the XMLTV categories. The XMLTV file is unpacked and scanned piece
  by piece and only the list's channels are parsed (epg.ovh/plar.gz, 10 days: under 50 MB of memory
  instead of 600). A copy younger than 12 hours is used at a start without a download.
- **Channel list**: read again every 4 hours (when nothing plays), its groups optionally as Kodi's
  channel groups.
- **Stream information** (Kodi's player process info): server, time shift, bitrate and download speed.

## Installation

1. Kodi: Settings → System → Add-ons → enable "Unknown sources".
2. Settings → File manager → Add source → `https://notoco.github.io/univ/`.
3. Add-ons → Install from zip file → that source → `repository.notoco.univ.zip`.
4. Install from repository → Notoco Univ Repo → PVR clients → Notoco TV.

Kodi installs FFmpeg Tools from the CoreELEC repository together with the add-on.

## Settings

| Setting | What it does |
| --- | --- |
| Channel list source | A file (local or network path) or a typed web address of the M3U list |
| Channel groups from the list | The `group-title` groups as Kodi's channel groups (off by default) |
| Programme guide (XMLTV) URL | Address or path, plain or .gz; `https://epg.ovh/plar.gz` has 8 days back for the archive |
| Backup server | `host:port` used when the server from the list fails, empty = none |
| Live delay | 3–30 s behind the broadcast, below about 8 s the picture may stop for a moment |
| Resume archive programmes | Asks "Resume from…" for a programme watched in part (off by default) |
| Recording folder | Where recordings are saved (local or network) |

## How it works

- **ArchiveReader**: the DVR archive as one virtual MPEG-TS file. Every segment gets a fixed-size
  slot, so Kodi's byte seeks map to time, and one thread downloads the segments around the read
  position. Near the broadcast the data goes out at the playback rate.
- **LiveReader**: the plain live list, for a channel without an archive.
- **Recorder**: timers and recordings from the archive, .mp4 by FFmpeg Tools.
- **Guide**, **Playlist**: XMLTV and M3U parsers.
- **service.py**: writes a keymap for the |<< and >>| keys and handles them (Kodi reads keymaps
  only from its own folders). It also keeps the watched positions of archive programmes
  (`resume.json`); the add-on tells it which programme it opened (`opened.txt`).

## Build

Needs a Kodi source tree (`xbmc`, branch `Piers` for Kodi 22, `Omega` for Kodi 21) and a cross
compiler: `aarch64-linux-gnu` (`build/aarch64-toolchain.cmake`) or, for Amlogic-ng,
`arm-linux-gnueabihf` (`build/arm-ng-toolchain.cmake`). The PVR API version comes from Kodi's headers.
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

Copy `install-notoco/pvr.notoco.tv` (addon.xml, icon, resources, service.py,
`pvr.notoco.tv.so.<version>`) to its folder (for ng, add `~ng` to the add-on version) and rebuild
the repository indexes and zips.

The add-on is limited to CoreELEC in two ways:
- it imports `service.coreelec.settings`, which exists nowhere else;
- the 64-bit builds have `<platform>linux-aarch64</platform>`.

Kodi on Amlogic-ng (armv8-a in 32-bit mode) has no `linux-armv7` platform tag, only `linux`. So
the ng build is also visible on a Kodi 21 Amlogic-ne box, but `~ng` makes its version lower, and ne
takes its own build. Release every variant with the same number.

## Code style

`.clang-format` (Kodi's add-on style, 120 columns), English comments, no one-letter names, and a
one-line comment for every function that is not part of Kodi's API.

## License

GPL-2.0-or-later, see [LICENSE.md](LICENSE.md).
