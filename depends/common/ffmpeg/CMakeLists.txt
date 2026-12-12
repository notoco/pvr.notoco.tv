cmake_minimum_required(VERSION 3.5...4.0)
project(ffmpeg)

# Only the headers of FFmpeg: the add-on uses the FFmpeg inside Kodi (recordings become .mp4),
# so its structures must be those of Kodi's version: Kodi 22 has 9.0.2 (this source), Kodi 21
# has 6.0.1 (the same as in Kodi's own tools/depends). Nothing is compiled.
set(HEADERS_CONF --disable-everything --disable-autodetect --disable-programs --disable-doc --disable-asm)

include(ExternalProject)
externalproject_add(ffmpeg9
                    SOURCE_DIR ${CMAKE_SOURCE_DIR}
                    CONFIGURE_COMMAND ${CMAKE_SOURCE_DIR}/configure --prefix=${CMAKE_INSTALL_PREFIX}
                      --incdir=${CMAKE_INSTALL_PREFIX}/include/ffmpeg9 ${HEADERS_CONF}
                    BUILD_COMMAND ""
                    INSTALL_COMMAND make install-headers)
externalproject_add(ffmpeg6
                    URL https://ffmpeg.org/releases/ffmpeg-6.0.1.tar.gz
                    URL_HASH SHA512=945e34840092dc0fd3824eb1af2be79868af2afb4fe13159b19a9bcfc464cc4d53243c13ff065199290e9393ddbf4b1c5c8abccf83a31a31d6c7490e499fd1fc
                    CONFIGURE_COMMAND <SOURCE_DIR>/configure --prefix=${CMAKE_INSTALL_PREFIX}
                      --incdir=${CMAKE_INSTALL_PREFIX}/include/ffmpeg6 ${HEADERS_CONF}
                    BUILD_COMMAND ""
                    INSTALL_COMMAND make install-headers)

install(CODE "message(Done)")
