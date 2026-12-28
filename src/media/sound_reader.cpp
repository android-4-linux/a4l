// SPDX-License-Identifier: Apache-2.0
// Provenance: FFmpeg public API (libavcodec, libavformat, libavutil and
// libswresample, LGPL, dynamic link only: dlopen'd RTLD_LOCAL, as
// audio/soundpool.cpp does). No GPL-3.0 sources.
#include "media/sound_reader.h"

#include "acl_config.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <limits>

namespace acl::media {
namespace {

class FileSource : public ByteSource {
 public:
  FileSource(int fd, std::int64_t offset, std::int64_t length)
      : fd_(fd), offset_(offset), length_(length) {}
  ~FileSource() override { ::close(fd_); }
  FileSource(const FileSource&) = delete;
  FileSource& operator=(const FileSource&) = delete;

  int read_at(std::int64_t at, std::uint8_t* out, int n) override {
    if (at < 0)
      return -1;
    n = static_cast<int>(std::min<std::int64_t>(n, length_ - at));
    if (n <= 0)
      return 0;
    for (;;) {
      const ssize_t r = ::pread(fd_, out, std::size_t(n), offset_ + at);
      if (r >= 0)
        return static_cast<int>(r);
      if (errno != EINTR)
        return -1;
    }
  }
  std::int64_t size() override { return length_; }

 private:
  const int fd_;
  const std::int64_t offset_;
  const std::int64_t length_;
};

}  // namespace

std::unique_ptr<ByteSource> file_source(int fd,
                                        std::int64_t offset,
                                        std::int64_t length) {
  struct stat st{};
  if (offset < 0 || length < 0 || ::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode))
    return nullptr;
  const int own = ::fcntl(fd, F_DUPFD_CLOEXEC, 3);
  if (own < 0)
    return nullptr;
  const std::int64_t there = std::max<std::int64_t>(st.st_size - offset, 0);
  return std::make_unique<FileSource>(own, offset, std::min(length, there));
}

}  // namespace acl::media

#if ACL_HAVE_FFMPEG

#include <dlfcn.h>

#include <mutex>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/mem.h>
#include <libavutil/samplefmt.h>
#include <libswresample/swresample.h>
}

// See media/audio_decoder.cpp.
#define ACL_FF_CH_LAYOUT (LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(57, 28, 100))

#include "log/log.h"
#include "media/ff_open.h"

namespace acl::media {
namespace {

constexpr const char* kTag = "acl.media.reader";
constexpr int kIoBytes = 32 * 1024;

struct Ff {
#define FF_FN(n) decltype(&::n) n = nullptr
  FF_FN(av_malloc);
  FF_FN(av_freep);
  FF_FN(av_strerror);
  FF_FN(av_frame_alloc);
  FF_FN(av_frame_free);
#if ACL_FF_CH_LAYOUT
  FF_FN(av_channel_layout_default);
#else
  FF_FN(av_get_default_channel_layout);
#endif
  FF_FN(swr_init);
  FF_FN(swr_convert);
  FF_FN(swr_free);
  FF_FN(swr_get_out_samples);
#if ACL_FF_CH_LAYOUT
  FF_FN(swr_alloc_set_opts2);
#else
  FF_FN(swr_alloc_set_opts);
#endif
  FF_FN(av_packet_alloc);
  FF_FN(av_packet_free);
  FF_FN(av_packet_unref);
  FF_FN(avcodec_find_decoder);
  FF_FN(avcodec_alloc_context3);
  FF_FN(avcodec_free_context);
  FF_FN(avcodec_parameters_to_context);
  FF_FN(avcodec_open2);
  FF_FN(avcodec_send_packet);
  FF_FN(avcodec_receive_frame);
  FF_FN(avcodec_flush_buffers);
  FF_FN(avformat_alloc_context);
  FF_FN(avformat_open_input);
  FF_FN(avformat_close_input);
  FF_FN(avformat_find_stream_info);
  FF_FN(av_find_best_stream);
  FF_FN(av_read_frame);
  FF_FN(av_seek_frame);
  FF_FN(avio_alloc_context);
  FF_FN(avio_context_free);
#undef FF_FN
  bool ok = false;
};

const Ff& ffmpeg() {
  static Ff ff;
  static std::once_flag once;
  std::call_once(once, [] {
    void* libs[4] = {ff_open(kTag, "libavutil.so", LIBAVUTIL_VERSION_MAJOR,
                             "avutil_version"),
                     ff_open(kTag, "libswresample.so",
                             LIBSWRESAMPLE_VERSION_MAJOR, "swresample_version"),
                     ff_open(kTag, "libavcodec.so", LIBAVCODEC_VERSION_MAJOR,
                             "avcodec_version"),
                     ff_open(kTag, "libavformat.so", LIBAVFORMAT_VERSION_MAJOR,
                             "avformat_version")};
    if (std::ranges::find(libs, nullptr) != std::end(libs)) {
      log::w(kTag, "FFmpeg could not be loaded; no sound file plays");
      return;
    }
    bool all = true;
    const auto sym = [&](const char* n) -> void* {
      for (void* lib : libs) {
        if (void* s = ::dlsym(lib, n))
          return s;
      }
      all = false;
      log::w(kTag, "FFmpeg has no {}", n);
      return nullptr;
    };
#define FF_BIND(n) ff.n = reinterpret_cast<decltype(ff.n)>(sym(#n))
    FF_BIND(av_malloc);
    FF_BIND(av_freep);
    FF_BIND(av_strerror);
    FF_BIND(av_frame_alloc);
    FF_BIND(av_frame_free);
#if ACL_FF_CH_LAYOUT
    FF_BIND(av_channel_layout_default);
#else
    FF_BIND(av_get_default_channel_layout);
#endif
    FF_BIND(swr_init);
    FF_BIND(swr_convert);
    FF_BIND(swr_free);
    FF_BIND(swr_get_out_samples);
#if ACL_FF_CH_LAYOUT
    FF_BIND(swr_alloc_set_opts2);
#else
    FF_BIND(swr_alloc_set_opts);
#endif
    FF_BIND(av_packet_alloc);
    FF_BIND(av_packet_free);
    FF_BIND(av_packet_unref);
    FF_BIND(avcodec_find_decoder);
    FF_BIND(avcodec_alloc_context3);
    FF_BIND(avcodec_free_context);
    FF_BIND(avcodec_parameters_to_context);
    FF_BIND(avcodec_open2);
    FF_BIND(avcodec_send_packet);
    FF_BIND(avcodec_receive_frame);
    FF_BIND(avcodec_flush_buffers);
    FF_BIND(avformat_alloc_context);
    FF_BIND(avformat_open_input);
    FF_BIND(avformat_close_input);
    FF_BIND(avformat_find_stream_info);
    FF_BIND(av_find_best_stream);
    FF_BIND(av_read_frame);
    FF_BIND(av_seek_frame);
    FF_BIND(avio_alloc_context);
    FF_BIND(avio_context_free);
#undef FF_BIND
    ff.ok = all;
  });
  return ff;
}

std::string ff_error(const char* what, int code) {
  char buf[128] = {0};
  ffmpeg().av_strerror(code, buf, sizeof(buf));
  return std::string(what) + ": " + buf;
}

}  // namespace

struct SoundReader::Impl {
  std::unique_ptr<ByteSource> from;
  std::int64_t at = 0;  // where the next byte is read
  AVIOContext* io = nullptr;
  AVFormatContext* file = nullptr;
  AVCodecContext* dec = nullptr;
  SwrContext* swr = nullptr;
  AVPacket* packet = nullptr;
  AVFrame* frame = nullptr;
  int stream = -1;
  int rate = 0;
  int channels = 0;
  bool ended = false;            // the file has no more packets
  std::int64_t drop_until = -1;  // samples before this one, after a seek

  ~Impl() {
    const Ff& ff = ffmpeg();
    if (packet != nullptr)
      ff.av_packet_free(&packet);
    if (frame != nullptr)
      ff.av_frame_free(&frame);
    if (swr != nullptr)
      ff.swr_free(&swr);
    if (dec != nullptr)
      ff.avcodec_free_context(&dec);
    if (file != nullptr)
      ff.avformat_close_input(&file);
    if (io != nullptr) {
      ff.av_freep(&io->buffer);
      ff.avio_context_free(&io);
    }
  }

  static int on_read(void* self, std::uint8_t* out, int n) {
    auto* d = static_cast<Impl*>(self);
    const int r = d->from->read_at(d->at, out, n);
    if (r <= 0)
      return r == 0 ? AVERROR_EOF : AVERROR(EIO);
    d->at += r;
    return r;
  }

  static std::int64_t on_seek(void* self, std::int64_t to, int whence) {
    auto* d = static_cast<Impl*>(self);
    const std::int64_t size = d->from->size();
    whence &= ~AVSEEK_FORCE;
    if (whence == AVSEEK_SIZE)
      return size >= 0 ? size : AVERROR(ENOSYS);
    if (whence == SEEK_CUR)
      to += d->at;
    else if (whence == SEEK_END)
      to = size >= 0 ? size + to : -1;
    if (to < 0)
      return AVERROR(EINVAL);
    d->at = to;
    return to;
  }

  bool convert(std::vector<std::int16_t>* pcm) {
    const Ff& ff = ffmpeg();
    const auto ch = std::size_t(channels);
    const int room = ff.swr_get_out_samples(swr, frame->nb_samples);
    if (room <= 0)
      return false;
    const std::size_t had = pcm->size();
    pcm->resize(had + std::size_t(room) * ch);
    auto* out = reinterpret_cast<std::uint8_t*>(pcm->data() + had);
    const int n = ff.swr_convert(
        swr, &out, room, const_cast<const std::uint8_t**>(frame->extended_data),
        frame->nb_samples);
    std::size_t got = n > 0 ? std::size_t(n) : 0;
    pcm->resize(had + got * ch);
    if (drop_until < 0 || got == 0)
      return got > 0;
    // Sound from before the place sought: a file is entered at a packet.
    const std::int64_t ts = frame->best_effort_timestamp;
    if (ts == AV_NOPTS_VALUE) {
      drop_until = -1;
      return true;
    }
    const AVStream* s = file->streams[stream];
    const std::int64_t start =
        s->start_time != AV_NOPTS_VALUE ? s->start_time : 0;
    const std::int64_t first =
        static_cast<std::int64_t>(static_cast<double>(ts - start) *
                                  s->time_base.num / s->time_base.den * rate);
    const std::int64_t drop = drop_until - first;
    if (drop >= static_cast<std::int64_t>(got)) {
      pcm->resize(had);
      return false;
    }
    if (drop > 0)
      pcm->erase(pcm->begin() + std::ptrdiff_t(had),
                 pcm->begin() + std::ptrdiff_t(had + std::size_t(drop) * ch));
    drop_until = -1;
    return true;
  }
};

SoundReader::SoundReader() : d_(std::make_unique<Impl>()) {}
SoundReader::~SoundReader() = default;
int SoundReader::sample_rate() const noexcept {
  return d_->rate;
}
int SoundReader::channels() const noexcept {
  return d_->channels;
}
std::int64_t SoundReader::duration_ms() const noexcept {
  const std::int64_t us = d_->file->duration;
  return us == AV_NOPTS_VALUE || us < 0 ? -1 : us / (AV_TIME_BASE / 1000);
}

std::unique_ptr<SoundReader> SoundReader::open(std::unique_ptr<ByteSource> from,
                                               std::string* error) {
  const Ff& ff = ffmpeg();
  const auto no = [&](std::string why) -> std::unique_ptr<SoundReader> {
    *error = std::move(why);
    return nullptr;
  };
  if (!ff.ok)
    return no("no FFmpeg");
  if (!from)
    return no("not a file");
  std::unique_ptr<SoundReader> r(new SoundReader());
  Impl& d = *r->d_;
  d.from = std::move(from);
  auto* buf = static_cast<unsigned char*>(ff.av_malloc(kIoBytes));
  d.io = buf == nullptr
             ? nullptr
             : ff.avio_alloc_context(buf, kIoBytes, 0, &d, &Impl::on_read,
                                     nullptr, &Impl::on_seek);
  if (d.io == nullptr) {
    ff.av_freep(&buf);
    return no("no memory");
  }
  d.file = ff.avformat_alloc_context();
  if (d.file == nullptr)
    return no("no memory");
  d.file->pb = d.io;
  // It frees the context, and sets it to null, where it fails.
  if (const int rc = ff.avformat_open_input(&d.file, nullptr, nullptr, nullptr);
      rc < 0)
    return no(ff_error("not opened", rc));
  if (const int rc = ff.avformat_find_stream_info(d.file, nullptr); rc < 0)
    return no(ff_error("not read", rc));
  d.stream =
      ff.av_find_best_stream(d.file, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
  if (d.stream < 0)
    return no("no sound in it");
  for (unsigned i = 0; i < d.file->nb_streams; ++i)
    if (static_cast<int>(i) != d.stream)
      d.file->streams[i]->discard = AVDISCARD_ALL;
  const AVCodecParameters* par = d.file->streams[d.stream]->codecpar;
  const AVCodec* codec = ff.avcodec_find_decoder(par->codec_id);
  if (codec == nullptr)
    return no("this FFmpeg does not decode it");
  d.dec = ff.avcodec_alloc_context3(codec);
  if (d.dec == nullptr || ff.avcodec_parameters_to_context(d.dec, par) < 0)
    return no("no memory");
  d.dec->pkt_timebase = d.file->streams[d.stream]->time_base;
  if (const int rc = ff.avcodec_open2(d.dec, codec, nullptr); rc < 0)
    return no(ff_error("the decoder did not start", rc));
  d.rate = d.dec->sample_rate;
#if ACL_FF_CH_LAYOUT
  const int in_channels = d.dec->ch_layout.nb_channels;
#else
  const int in_channels = d.dec->channels;
#endif
  if (d.rate <= 0 || in_channels <= 0)
    return no("the sound has no rate");
  d.channels = std::min(in_channels, 2);
#if ACL_FF_CH_LAYOUT
  AVChannelLayout out;
  ff.av_channel_layout_default(&out, d.channels);
  int rc = ff.swr_alloc_set_opts2(&d.swr, &out, AV_SAMPLE_FMT_S16, d.rate,
                                  &d.dec->ch_layout, d.dec->sample_fmt, d.rate,
                                  0, nullptr);
#else
  d.swr = ff.swr_alloc_set_opts(
      nullptr, ff.av_get_default_channel_layout(d.channels), AV_SAMPLE_FMT_S16,
      d.rate,
      d.dec->channel_layout != 0
          ? static_cast<std::int64_t>(d.dec->channel_layout)
          : ff.av_get_default_channel_layout(in_channels),
      d.dec->sample_fmt, d.rate, 0, nullptr);
  int rc = d.swr == nullptr ? AVERROR(ENOMEM) : 0;
#endif
  if (rc >= 0)
    rc = ff.swr_init(d.swr);
  if (rc < 0)
    return no(ff_error("not converted", rc));
  d.packet = ff.av_packet_alloc();
  d.frame = ff.av_frame_alloc();
  if (d.packet == nullptr || d.frame == nullptr)
    return no("no memory");
  return r;
}

void SoundReader::read(std::vector<std::int16_t>* pcm) {
  Impl& d = *d_;
  const Ff& ff = ffmpeg();
  pcm->clear();
  for (;;) {
    const int got = ff.avcodec_receive_frame(d.dec, d.frame);
    if (got == 0) {
      if (d.convert(pcm))
        return;
      continue;
    }
    if (got != AVERROR(EAGAIN) || d.ended)
      return;
    if (ff.av_read_frame(d.file, d.packet) < 0) {
      d.ended = true;
      ff.avcodec_send_packet(d.dec, nullptr);  // what the decoder still holds
      continue;
    }
    // A packet it cannot decode is passed over, as a scratch is.
    if (d.packet->stream_index == d.stream)
      ff.avcodec_send_packet(d.dec, d.packet);
    ff.av_packet_unref(d.packet);
  }
}

bool SoundReader::seek(std::int64_t ms) {
  Impl& d = *d_;
  const Ff& ff = ffmpeg();
  ms = std::max<std::int64_t>(ms, 0);
  const AVStream* s = d.file->streams[d.stream];
  const std::int64_t start =
      s->start_time != AV_NOPTS_VALUE ? s->start_time : 0;
  const std::int64_t ts =
      start + static_cast<std::int64_t>(static_cast<double>(ms) / 1000 *
                                        s->time_base.den / s->time_base.num);
  if (const int rc =
          ff.av_seek_frame(d.file, d.stream, ts, AVSEEK_FLAG_BACKWARD);
      rc < 0) {
    log::w(kTag, "{}", ff_error("no such place in the file", rc));
    return false;
  }
  ff.avcodec_flush_buffers(d.dec);
  ff.swr_init(d.swr);
  d.ended = false;
  d.drop_until = ms * d.rate / 1000;
  return true;
}

}  // namespace acl::media

#else  // !ACL_HAVE_FFMPEG

namespace acl::media {
struct SoundReader::Impl {};
SoundReader::SoundReader() = default;
SoundReader::~SoundReader() = default;
int SoundReader::sample_rate() const noexcept {
  return 0;
}
int SoundReader::channels() const noexcept {
  return 0;
}
std::int64_t SoundReader::duration_ms() const noexcept {
  return -1;
}
std::unique_ptr<SoundReader> SoundReader::open(std::unique_ptr<ByteSource>,
                                               std::string* error) {
  *error = "a4l was built without FFmpeg";
  return nullptr;
}
void SoundReader::read(std::vector<std::int16_t>* pcm) {
  pcm->clear();
}
bool SoundReader::seek(std::int64_t) {
  return false;
}
}  // namespace acl::media

#endif  // ACL_HAVE_FFMPEG
