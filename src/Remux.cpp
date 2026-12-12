// large files on 32-bit systems (recordings of several GB)
#define _FILE_OFFSET_BITS 64

#include "Remux.h"

#include <cstdio>
#include <string>
#include <vector>

#include <dlfcn.h>

#include <kodi/General.h>

extern "C"
{
#include <libavformat/avformat.h>
}

using namespace notoco;

namespace
{

// the FFmpeg functions used, from the FFmpeg inside Kodi
#define NOTOCO_FFMPEG_FUNCTIONS(X)                                                                                     \
  X(avutil_version)                                                                                                    \
  X(av_strerror)                                                                                                       \
  X(av_dict_set)                                                                                                       \
  X(av_dict_free)                                                                                                      \
  X(av_rescale_q)                                                                                                      \
  X(avcodec_parameters_copy)                                                                                           \
  X(av_packet_alloc)                                                                                                   \
  X(av_packet_free)                                                                                                    \
  X(av_packet_unref)                                                                                                   \
  X(av_packet_rescale_ts)                                                                                              \
  X(av_malloc)                                                                                                         \
  X(av_free)                                                                                                           \
  X(avio_alloc_context)                                                                                                \
  X(avio_context_free)                                                                                                 \
  X(avio_flush)                                                                                                        \
  X(avformat_alloc_context)                                                                                            \
  X(avformat_open_input)                                                                                               \
  X(avformat_find_stream_info)                                                                                         \
  X(avformat_close_input)                                                                                              \
  X(av_guess_format)                                                                                                   \
  X(avformat_alloc_output_context2)                                                                                    \
  X(avformat_free_context)                                                                                             \
  X(avformat_query_codec)                                                                                              \
  X(avformat_new_stream)                                                                                               \
  X(avformat_write_header)                                                                                             \
  X(av_read_frame)                                                                                                     \
  X(av_interleaved_write_frame)                                                                                        \
  X(av_write_trailer)

struct Api
{
#define NOTOCO_MEMBER(name) decltype(&::name) name = nullptr;
  NOTOCO_FFMPEG_FUNCTIONS(NOTOCO_MEMBER)
#undef NOTOCO_MEMBER
};

// Kodi's FFmpeg when it has every function and the version of the headers (its structures),
// nullptr otherwise (the reason logged once)
const Api* KodiFFmpeg()
{
  static const Api* const ready = []() -> const Api*
  {
    static Api api;
#if defined(__ANDROID__)
    // Kodi and its FFmpeg are one library on Android
    void* const libraries[] = {dlopen("libkodi.so", RTLD_NOW | RTLD_NOLOAD)};
#else
    // the FFmpeg libraries Kodi is linked with, by the versions of the headers
    const auto loaded = [](const char* name, int major)
    { return dlopen((std::string(name) + ".so." + std::to_string(major)).c_str(), RTLD_NOW | RTLD_NOLOAD); };
    void* const libraries[] = {loaded("libavformat", LIBAVFORMAT_VERSION_MAJOR),
                               loaded("libavcodec", LIBAVCODEC_VERSION_MAJOR),
                               loaded("libavutil", LIBAVUTIL_VERSION_MAJOR)};
#endif
    const auto find = [&libraries](const char* name) -> void*
    {
      for (void* library : libraries)
      {
        if (library)
        {
          if (void* const function = dlsym(library, name))
            return function;
        }
      }
      return nullptr;
    };
#define NOTOCO_LOOKUP(name)                                                                                            \
  api.name = reinterpret_cast<decltype(api.name)>(find(#name));                                                        \
  if (!api.name)                                                                                                       \
  {                                                                                                                    \
    kodi::Log(ADDON_LOG_ERROR, "Remux - Kodi's FFmpeg has no %s, recordings stay .ts", #name);                         \
    return nullptr;                                                                                                    \
  }
    NOTOCO_FFMPEG_FUNCTIONS(NOTOCO_LOOKUP)
#undef NOTOCO_LOOKUP
    const unsigned int version = api.avutil_version();
    if (AV_VERSION_MAJOR(version) != LIBAVUTIL_VERSION_MAJOR)
    {
      kodi::Log(ADDON_LOG_ERROR, "Remux - Kodi's FFmpeg is libavutil %u, the add-on is for %d, recordings stay .ts",
                AV_VERSION_MAJOR(version), LIBAVUTIL_VERSION_MAJOR);
      return nullptr;
    }
    return &api;
  }();
  return ready;
}

std::string ErrorText(const Api& api, int error)
{
  char text[AV_ERROR_MAX_STRING_SIZE] = {};
  api.av_strerror(error, text, sizeof(text));
  return text;
}

// Files read and written by the add-on, FFmpeg only gets their bytes: Kodi's FFmpeg may have
// no file protocol (or a protocol whitelist), so its own opening is never used
constexpr int IO_BUFFER = 256 * 1024;

int ReadFile(void* opaque, uint8_t* buffer, int size)
{
  const size_t read = std::fread(buffer, 1, static_cast<size_t>(size), static_cast<FILE*>(opaque));
  return read > 0 ? static_cast<int>(read) : AVERROR_EOF;
}

#if LIBAVFORMAT_VERSION_MAJOR >= 61
int WriteFile(void* opaque, const uint8_t* buffer, int size)
#else
int WriteFile(void* opaque, uint8_t* buffer, int size)
#endif
{
  return std::fwrite(buffer, 1, static_cast<size_t>(size), static_cast<FILE*>(opaque)) == static_cast<size_t>(size)
             ? size
             : AVERROR(EIO);
}

int64_t SeekFile(void* opaque, int64_t offset, int whence)
{
  FILE* const file = static_cast<FILE*>(opaque);
  if (whence & AVSEEK_SIZE)
  {
    const off_t position = ftello(file);
    if (fseeko(file, 0, SEEK_END) != 0)
      return AVERROR(EIO);
    const off_t size = ftello(file);
    fseeko(file, position, SEEK_SET);
    return size;
  }
  return fseeko(file, static_cast<off_t>(offset), whence & ~AVSEEK_FORCE) == 0 ? ftello(file) : AVERROR(EIO);
}

AVIOContext* OpenFile(const Api& api, const char* path, bool write)
{
  FILE* const file = std::fopen(path, write ? "w+b" : "rb");
  if (!file)
    return nullptr;
  unsigned char* const buffer = static_cast<unsigned char*>(api.av_malloc(IO_BUFFER));
  AVIOContext* const io = buffer ? api.avio_alloc_context(buffer, IO_BUFFER, write ? 1 : 0, file, ReadFile,
                                                          write ? WriteFile : nullptr, SeekFile)
                                 : nullptr;
  if (!io)
  {
    api.av_free(buffer);
    std::fclose(file);
  }
  return io;
}

bool CloseFile(const Api& api, AVIOContext*& io)
{
  if (!io)
    return true;
  api.avio_flush(io);
  const bool ok = io->error >= 0;
  FILE* const file = static_cast<FILE*>(io->opaque);
  api.av_free(io->buffer);
  api.avio_context_free(&io);
  return std::fclose(file) == 0 && ok;
}

// the MP4 muxer opens the output again (moving the index to the start): through the add-on too
int OpenForMuxer(AVFormatContext* context, AVIOContext** io, const char* url, int flags, AVDictionary**)
{
  *io = OpenFile(*static_cast<const Api*>(context->opaque), url, (flags & AVIO_FLAG_WRITE) != 0);
  return *io ? 0 : AVERROR(EIO);
}

int CloseForMuxer(AVFormatContext* context, AVIOContext* io)
{
  return CloseFile(*static_cast<const Api*>(context->opaque), io) ? 0 : AVERROR(EIO);
}

// everything FFmpeg opened, closed in any case
struct Contexts
{
  const Api& api;
  AVFormatContext* input = nullptr;
  AVFormatContext* output = nullptr;
  AVIOContext* inputFile = nullptr;
  AVPacket* packet = nullptr;

  explicit Contexts(const Api& kodiApi) : api(kodiApi) {}
  // false when the output file was not written completely
  bool Close()
  {
    api.av_packet_free(&packet);
    api.avformat_close_input(&input);
    CloseFile(api, inputFile);
    bool ok = true;
    if (output)
    {
      ok = CloseFile(api, output->pb);
      api.avformat_free_context(output);
      output = nullptr;
    }
    return ok;
  }
  ~Contexts() { Close(); }
};

// a stream the output gets: video and audio the format can hold, with known parameters
bool Wanted(const Api& api, const AVOutputFormat* format, const AVCodecParameters* parameters)
{
  if (api.avformat_query_codec(format, parameters->codec_id, FF_COMPLIANCE_NORMAL) != 1)
    return false;
  if (parameters->codec_type == AVMEDIA_TYPE_VIDEO)
    return parameters->width > 0 && parameters->height > 0;
  if (parameters->codec_type == AVMEDIA_TYPE_AUDIO)
    return parameters->sample_rate > 0 && parameters->ch_layout.nb_channels > 0;
  return false;
}

// The MP4 writer of Kodi's FFmpeg that keeps the most streams: Kodi builds FFmpeg with few
// writers (CoreELEC: no "mp4", but "ipod", the same MP4 for H.264, AAC and AC-3, and "mov" for
// any codec)
const AVOutputFormat* ChooseFormat(const Api& api, const AVFormatContext* input)
{
  const AVOutputFormat* chosen = nullptr;
  unsigned int chosenStreams = 0;
  for (const char* name : {"mp4", "ipod", "mov"})
  {
    const AVOutputFormat* const format = api.av_guess_format(name, nullptr, nullptr);
    if (!format)
      continue;
    unsigned int streams = 0;
    for (unsigned int index = 0; index < input->nb_streams; ++index)
      streams += Wanted(api, format, input->streams[index]->codecpar) ? 1 : 0;
    if (streams > chosenStreams)
    {
      chosen = format;
      chosenStreams = streams;
    }
  }
  return chosen;
}

} // namespace

bool notoco::RemuxToMp4(const std::string& ts, const std::string& mp4)
{
  const Api* const kodiApi = KodiFFmpeg();
  if (!kodiApi)
    return false;
  const Api& api = *kodiApi;
  Contexts contexts(api);
  contexts.inputFile = OpenFile(api, ts.c_str(), false);
  contexts.input = contexts.inputFile ? api.avformat_alloc_context() : nullptr;
  if (!contexts.input)
  {
    kodi::Log(ADDON_LOG_ERROR, "Remux - %s not opened", ts.c_str());
    return false;
  }
  contexts.input->pb = contexts.inputFile;
  int result = api.avformat_open_input(&contexts.input, ts.c_str(), nullptr, nullptr);
  if (result < 0)
  {
    kodi::Log(ADDON_LOG_ERROR, "Remux - %s not opened: %s", ts.c_str(), ErrorText(api, result).c_str());
    return false;
  }
  result = api.avformat_find_stream_info(contexts.input, nullptr);
  if (result < 0)
  {
    kodi::Log(ADDON_LOG_ERROR, "Remux - streams of %s not found: %s", ts.c_str(), ErrorText(api, result).c_str());
    return false;
  }
  const AVOutputFormat* const format = ChooseFormat(api, contexts.input);
  if (!format)
  {
    kodi::Log(ADDON_LOG_ERROR, "Remux - no MP4 writer in Kodi's FFmpeg for the streams of %s", ts.c_str());
    return false;
  }
  result = api.avformat_alloc_output_context2(&contexts.output, format, nullptr, mp4.c_str());
  if (result < 0)
  {
    kodi::Log(ADDON_LOG_ERROR, "Remux - %s not created: %s", mp4.c_str(), ErrorText(api, result).c_str());
    return false;
  }

  AVFormatContext* input = contexts.input;
  AVFormatContext* output = contexts.output;
  std::vector<int> outputIndex(input->nb_streams, -1);
  for (unsigned int index = 0; index < input->nb_streams; ++index)
  {
    const AVCodecParameters* parameters = input->streams[index]->codecpar;
    if (!Wanted(api, format, parameters))
      continue;
    AVStream* stream = api.avformat_new_stream(output, nullptr);
    if (!stream || api.avcodec_parameters_copy(stream->codecpar, parameters) < 0)
      return false;
    stream->codecpar->codec_tag = 0;
    stream->time_base = input->streams[index]->time_base;
    outputIndex[index] = stream->index;
  }

  AVDictionary* options = nullptr;
  api.av_dict_set(&options, "movflags", "+faststart", 0);
  // the brand of a plain MP4 also when the writer is "ipod" or "mov" (M4V or QuickTime otherwise)
  api.av_dict_set(&options, "brand", "isom", 0);
  output->opaque = const_cast<Api*>(&api);
  output->io_open = OpenForMuxer;
  output->io_close2 = CloseForMuxer;
  output->pb = OpenFile(api, mp4.c_str(), true);
  result = output->pb ? 0 : AVERROR(EIO);
  if (result >= 0)
    result = api.avformat_write_header(output, &options);
  api.av_dict_free(&options);

  // the MP4 starts at 0; the time never goes back (a gap or an overlap of archive segments)
  const int64_t start = input->start_time != AV_NOPTS_VALUE ? input->start_time : 0;
  std::vector<int64_t> lastDts(output->nb_streams, AV_NOPTS_VALUE);
  contexts.packet = api.av_packet_alloc();
  AVPacket* packet = contexts.packet;
  while (result >= 0 && packet && (result = api.av_read_frame(input, packet)) >= 0)
  {
    const int index = packet->stream_index;
    if (index < 0 || index >= static_cast<int>(outputIndex.size()) || outputIndex[index] < 0)
    {
      api.av_packet_unref(packet);
      continue;
    }
    if (packet->dts == AV_NOPTS_VALUE)
      packet->dts = packet->pts;
    if (packet->dts == AV_NOPTS_VALUE)
    {
      api.av_packet_unref(packet);
      continue;
    }
    const AVRational inputBase = input->streams[index]->time_base;
    const int target = outputIndex[index];
    const int64_t offset = api.av_rescale_q(start, AV_TIME_BASE_Q, inputBase);
    packet->dts -= offset;
    if (packet->pts != AV_NOPTS_VALUE)
      packet->pts -= offset;
    api.av_packet_rescale_ts(packet, inputBase, output->streams[target]->time_base);
    if (lastDts[target] != AV_NOPTS_VALUE && packet->dts <= lastDts[target])
    {
      packet->dts = lastDts[target] + 1;
      if (packet->pts != AV_NOPTS_VALUE && packet->pts < packet->dts)
        packet->pts = packet->dts;
    }
    lastDts[target] = packet->dts;
    packet->stream_index = target;
    packet->pos = -1;
    result = api.av_interleaved_write_frame(output, packet);
  }
  if (result == AVERROR_EOF)
    result = 0;
  if (result >= 0)
    result = api.av_write_trailer(output);
  if (!contexts.Close() && result >= 0)
    result = AVERROR(EIO);
  if (result < 0)
  {
    kodi::Log(ADDON_LOG_ERROR, "Remux - %s not written: %s", mp4.c_str(), ErrorText(api, result).c_str());
    std::remove(mp4.c_str());
    return false;
  }
  return true;
}
