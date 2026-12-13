cmake_minimum_required(VERSION 3.5...4.0)
project(pvr.notoco.tv)

set(CMAKE_MODULE_PATH ${CMAKE_MODULE_PATH} ${PROJECT_SOURCE_DIR})

# no GNU unique symbols: disabling the add-on unloads the library, a new build loads without a Kodi restart
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -fno-gnu-unique")
endif()

find_package(Kodi REQUIRED)
find_package(pugixml REQUIRED)
find_package(ZLIB REQUIRED)

include_directories(${KODI_INCLUDE_DIR}/..
                    ${PUGIXML_INCLUDE_DIRS}
                    ${ZLIB_INCLUDE_DIRS})

set(DEPLIBS ${PUGIXML_LIBRARIES}
            ${ZLIB_LIBRARIES}
            ${CMAKE_DL_LIBS})

set(NOTOCO_SOURCES src/Addon.cpp
                   src/ArchiveReader.cpp
                   src/Client.cpp
                   src/Guide.cpp
                   src/LiveReader.cpp
                   src/Playlist.cpp
                   src/Recorder.cpp
                   src/Remux.cpp
                   src/Utils.cpp
                   src/Xtream.cpp)

set(NOTOCO_HEADERS src/ArchiveReader.h
                   src/Client.h
                   src/Guide.h
                   src/LiveReader.h
                   src/Playlist.h
                   src/Recorder.h
                   src/Remux.h
                   src/Utils.h
                   src/Xtream.h)

# Kodi 21 (PVR API 8): GetChannelStreamProperties() has no PVR_SOURCE
file(STRINGS ${KODI_INCLUDE_DIR}/versions.h PVR_API_LINE REGEX "define ADDON_INSTANCE_VERSION_PVR +\"")
string(REGEX MATCH "\"([0-9]+)\\." PVR_API_MAJOR "${PVR_API_LINE}")
if(CMAKE_MATCH_1 LESS 9)
  add_definitions(-DNOTOCO_PVR_API_8)
endif()

# recordings become .mp4 with the FFmpeg inside Kodi: the headers of its version (only headers,
# depends/common/ffmpeg): Kodi 21 has FFmpeg 6, Kodi 22 FFmpeg 9
if(CMAKE_MATCH_1 LESS 9)
  set(FFMPEG_HEADERS ffmpeg6)
else()
  set(FFMPEG_HEADERS ffmpeg9)
endif()
find_path(FFMPEG_INCLUDE_DIR libavformat/avformat.h PATH_SUFFIXES ${FFMPEG_HEADERS} NO_SYSTEM_ENVIRONMENT_PATH)
find_path(FFMPEG_INCLUDE_DIR libavformat/avformat.h HINTS ${CMAKE_PREFIX_PATH} PATH_SUFFIXES include/${FFMPEG_HEADERS}
          NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH)
if(NOT FFMPEG_INCLUDE_DIR)
  message(FATAL_ERROR "FFmpeg headers (${FFMPEG_HEADERS}) not found")
endif()
include_directories(${FFMPEG_INCLUDE_DIR})

# 64-bit builds only for 64-bit Kodi (the repository hides them elsewhere); Android has its own tags
if(CORE_SYSTEM_NAME STREQUAL "linux" AND CMAKE_SYSTEM_PROCESSOR STREQUAL "aarch64")
  set(PLATFORM_TAG linux-aarch64)
endif()

# the add-on is for CoreELEC only on Linux
if(CORE_SYSTEM_NAME STREQUAL "android")
  set(NOTOCO_PLATFORM_IMPORTS "")
else()
  set(NOTOCO_PLATFORM_IMPORTS "
    <!-- CoreELEC only on Linux -->
    <import addon=\"service.coreelec.settings\" version=\"1.0.0\"/>")
endif()

addon_version(pvr.notoco.tv NOTOCO)
add_definitions(-DNOTOCO_VERSION=${NOTOCO_VERSION})

build_addon(pvr.notoco.tv NOTOCO DEPLIBS)

include(CPack)
