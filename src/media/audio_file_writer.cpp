// SPDX-License-Identifier: Apache-2.0
// Provenance: FFmpeg public API (libavcodec, libavformat and libavutil, LGPL,
// dynamic link only: dlopen'd RTLD_LOCAL, as media/audio_decoder.cpp does).
// No GPL-3.0 sources.
#include "media/audio_file_writer.h"

#include "acl_config.h"

#include <array>

namespace acl::media {
namespace {

constexpr std::array kAacRates = {8000,  11025, 12000, 16000, 22050, 24000,
                                  32000, 44100, 48000, 64000, 88200, 96000};
constexpr std::array kOpusRates = {8000, 12000, 16000, 24000, 48000};

template <std::size_t N>
int at_least(const std::array<int, N>& rates, int wanted) noexcept {
  for (const int r : rates)
    if (r >= wanted)
      return r;
  return rates.back();
}

}  // namespace

int AudioFileWriter::rate_for(AudioFileConfig::Codec codec,
                              int wanted) noexcept {
  return codec == AudioFileConfig::Codec::kOpus ? at_least(kOpusRates, wanted)
                                                : at_least(kAacRates, wanted);
}

}  // namespace acl::media

#if ACL_HAVE_FFMPEG

#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <mutex>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/mem.h>
#include <libavutil/samplefmt.h>
}

// See media/audio_decoder.cpp.
#define ACL_FF_CH_LAYOUT (LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(57, 28, 100))

#include "log/log.h"
#include "media/ff_open.h"

namespace acl::media {
namespace {

constexpr const char* kTag = "acl.media.writer";
constexpr int kIoBytes = 32 * 1024;

struct Ff {
#define FF_FN(n) decltype(&::n) n = nullptr
  FF_FN(av_malloc);
  FF_FN(av_freep);
  FF_FN(av_strerror);
  FF_FN(av_frame_alloc);
  FF_FN(av_frame_free);
  FF_FN(av_frame_get_buffer);
  FF_FN(av_frame_make_writable);
#if ACL_FF_CH_LAYOUT
  FF_FN(av_channel_layout_default);
  FF_FN(av_channel_layout_copy);
#else
  FF_FN(av_get_default_channel_layout);
#endif
  FF_FN(av_packet_alloc);
  FF_FN(av_packet_free);
  FF_FN(av_packet_rescale_ts);
  FF_FN(avcodec_find_encoder);
  FF_FN(avcodec_find_encoder_by_name);
  FF_FN(avcodec_alloc_context3);
  FF_FN(avcodec_free_context);
  FF_FN(avcodec_open2);
  FF_FN(avcodec_send_frame);
  FF_FN(avcodec_receive_packet);
  FF_FN(avcodec_parameters_from_context);
  FF_FN(avformat_alloc_output_context2);
  FF_FN(avformat_free_context);
  FF_FN(avformat_new_stream);
  FF_FN(avformat_write_header);
  FF_FN(av_interleaved_write_frame);
  FF_FN(av_write_trailer);
  FF_FN(avio_alloc_context);
  FF_FN(avio_context_free);
  FF_FN(avio_flush);
#undef FF_FN
  bool ok = false;
};

const Ff& ffmpeg() {
  static Ff ff;
  static std::once_flag once;
  std::call_once(once, [] {
    void* libs[3] = {ff_open(kTag, "libavutil.so", LIBAVUTIL_VERSION_MAJOR,
                             "avutil_version"),
                     ff_open(kTag, "libavcodec.so", LIBAVCODEC_VERSION_MAJOR,
                             "avcodec_version"),
                     ff_open(kTag, "libavformat.so", LIBAVFORMAT_VERSION_MAJOR,
                             "avformat_version")};
    if (std::ranges::find(libs, nullptr) != std::end(libs)) {
      log::w(kTag, "FFmpeg could not be loaded; nothing is recorded to a file");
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
    FF_BIND(av_frame_get_buffer);
    FF_BIND(av_frame_make_writable);
#if ACL_FF_CH_LAYOUT
    FF_BIND(av_channel_layout_default);
    FF_BIND(av_channel_layout_copy);
#else
    FF_BIND(av_get_default_channel_layout);
#endif
    FF_BIND(av_packet_alloc);
    FF_BIND(av_packet_free);
    FF_BIND(av_packet_rescale_ts);
    FF_BIND(avcodec_find_encoder);
    FF_BIND(avcodec_find_encoder_by_name);
    FF_BIND(avcodec_alloc_context3);
    FF_BIND(avcodec_free_context);
    FF_BIND(avcodec_open2);
    FF_BIND(avcodec_send_frame);
    FF_BIND(avcodec_receive_packet);
    FF_BIND(avcodec_parameters_from_context);
    FF_BIND(avformat_alloc_output_context2);
    FF_BIND(avformat_free_context);
    FF_BIND(avformat_new_stream);
    FF_BIND(avformat_write_header);
    FF_BIND(av_interleaved_write_frame);
    FF_BIND(av_write_trailer);
    FF_BIND(avio_alloc_context);
    FF_BIND(avio_context_free);
    FF_BIND(avio_flush);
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

const char* muxer_of(AudioFileConfig::File f) noexcept {
  switch (f) {
    case AudioFileConfig::File::k3gp:
      return "3gp";
    case AudioFileConfig::File::kAdts:
      return "adts";
    case AudioFileConfig::File::kOgg:
      return "ogg";
    case AudioFileConfig::File::kWebm:
      return "webm";
    case AudioFileConfig::File::kMp4:
      break;
  }
  return "mp4";
}

}  // namespace

struct AudioFileWriter::Impl {
  int fd = -1;
  std::int64_t at = 0;     // where the next byte goes
  std::int64_t size = 0;   // the furthest byte written
  std::int64_t sound = 0;  // the encoded sound, some of it not written yet
  AVIOContext* io = nullptr;
  AVFormatContext* mux = nullptr;
  AVCodecContext* enc = nullptr;
  AVStream* stream = nullptr;
  AVFrame* frame = nullptr;
  AVPacket* packet = nullptr;
  int channels = 1;
  int step = 1024;                  // the frames the encoder takes at a time
  std::vector<std::int16_t> spare;  // less than that, for the next write()
  std::int64_t pts = 0;
  bool header = false;
  bool failed = false;

  ~Impl() { close(); }

  void close() {
    const Ff& ff = ffmpeg();
    if (packet != nullptr)
      ff.av_packet_free(&packet);
    if (frame != nullptr)
      ff.av_frame_free(&frame);
    if (enc != nullptr)
      ff.avcodec_free_context(&enc);
    if (mux != nullptr)
      ff.avformat_free_context(mux);
    mux = nullptr;
    if (io != nullptr) {
      ff.av_freep(&io->buffer);
      ff.avio_context_free(&io);
    }
    if (fd >= 0)
      ::close(fd);
    fd = -1;
  }

#if LIBAVFORMAT_VERSION_MAJOR >= 61
  using IoByte = const std::uint8_t;
#else
  using IoByte = std::uint8_t;
#endif
  static int on_write(void* self, IoByte* data, int n) {
    auto* d = static_cast<Impl*>(self);
    int done = 0;
    while (done < n) {
      const ssize_t w = ::write(d->fd, data + done, std::size_t(n - done));
      if (w < 0 && errno == EINTR)
        continue;
      if (w <= 0)
        return AVERROR(w < 0 ? errno : EIO);
      done += static_cast<int>(w);
    }
    d->at += n;
    d->size = std::max(d->size, d->at);
    return n;
  }

  static std::int64_t on_seek(void* self, std::int64_t to, int whence) {
    auto* d = static_cast<Impl*>(self);
    if (whence == AVSEEK_SIZE)
      return d->size;
    const off_t r = ::lseek(d->fd, to, whence & ~AVSEEK_FORCE);
    if (r < 0)
      return AVERROR(errno);
    d->at = r;
    return r;
  }

  bool fail(const std::string& why) {
    if (!failed)
      log::w(kTag, "{}", why);
    failed = true;
    return false;
  }

  // `f` null at the end of the sound.
  bool encode(AVFrame* f) {
    const Ff& ff = ffmpeg();
    if (const int rc = ff.avcodec_send_frame(enc, f); rc < 0)
      return fail(ff_error("not encoded", rc));
    for (;;) {
      const int rc = ff.avcodec_receive_packet(enc, packet);
      if (rc == AVERROR(EAGAIN) || rc == AVERROR_EOF)
        return true;
      if (rc < 0)
        return fail(ff_error("not encoded", rc));
      ff.av_packet_rescale_ts(packet, enc->time_base, stream->time_base);
      packet->stream_index = stream->index;
      sound += packet->size;
      if (const int w = ff.av_interleaved_write_frame(mux, packet); w < 0)
        return fail(ff_error("not written", w));
    }
  }

  // One step of the encoder's, `n` frames of it at most.
  bool encode_pcm(const std::int16_t* pcm, int n) {
    const Ff& ff = ffmpeg();
    frame->nb_samples = step;
    if (const int rc = ff.av_frame_make_writable(frame); rc < 0)
      return fail(ff_error("no memory", rc));
    // Silence after the last of the sound: some encoders take whole steps only.
    const auto at_of = [&](int i, int c) -> float {
      return i < n ? static_cast<float>(pcm[i * channels + c]) / 32768.F : 0.F;
    };
    if (enc->sample_fmt == AV_SAMPLE_FMT_FLTP) {
      for (int c = 0; c < channels; ++c) {
        auto* out = reinterpret_cast<float*>(frame->data[c]);
        for (int i = 0; i < step; ++i)
          out[i] = at_of(i, c);
      }
    } else {
      auto* out = reinterpret_cast<float*>(frame->data[0]);
      for (int i = 0; i < step; ++i)
        for (int c = 0; c < channels; ++c)
          out[i * channels + c] = at_of(i, c);
    }
    frame->pts = pts;
    pts += n;
    return encode(frame);
  }
};

AudioFileWriter::AudioFileWriter() : d_(std::make_unique<Impl>()) {}
AudioFileWriter::~AudioFileWriter() = default;

std::unique_ptr<AudioFileWriter> AudioFileWriter::create(
    const AudioFileConfig& config,
    int fd,
    std::string* error) {
  const Ff& ff = ffmpeg();
  const auto no = [&](std::string why) -> std::unique_ptr<AudioFileWriter> {
    *error = std::move(why);
    return nullptr;
  };
  if (!ff.ok)
    return no("no FFmpeg");
  if (config.channels < 1 || config.channels > 2 ||
      rate_for(config.codec, config.sample_rate) != config.sample_rate)
    return no("a rate or channel count the encoder does not take");
  const bool opus = config.codec == AudioFileConfig::Codec::kOpus;
  // FFmpeg's own Opus encoder is marked experimental; libopus is not.
  const AVCodec* codec = opus ? ff.avcodec_find_encoder_by_name("libopus")
                              : ff.avcodec_find_encoder(AV_CODEC_ID_AAC);
  if (codec == nullptr)
    return no(opus ? "this FFmpeg has no libopus" : "this FFmpeg has no AAC");

  std::unique_ptr<AudioFileWriter> w(new AudioFileWriter());
  Impl& d = *w->d_;
  d.channels = config.channels;
  d.fd = ::fcntl(fd, F_DUPFD_CLOEXEC, 3);
  if (d.fd < 0)
    return no("the file is not open");
  // A pipe or a socket takes the sound too, where the format needs no index.
  const bool seeks = ::lseek(d.fd, 0, SEEK_SET) == 0;
  if (seeks && ::ftruncate(d.fd, 0) != 0)
    return no("the file cannot be written");

  if (const int rc = ff.avformat_alloc_output_context2(
          &d.mux, nullptr, muxer_of(config.file), nullptr);
      rc < 0)
    return no(ff_error("no such file format", rc));
  auto* buf = static_cast<unsigned char*>(ff.av_malloc(kIoBytes));
  if (buf == nullptr)
    return no("no memory");
  d.io = ff.avio_alloc_context(buf, kIoBytes, 1, &d, nullptr, &Impl::on_write,
                               seeks ? &Impl::on_seek : nullptr);
  if (d.io == nullptr) {
    ff.av_freep(&buf);
    return no("no memory");
  }
  d.mux->pb = d.io;
  // Without it the file names the FFmpeg that wrote it.
  d.mux->flags |= AVFMT_FLAG_BITEXACT;

  d.enc = ff.avcodec_alloc_context3(codec);
  d.stream = ff.avformat_new_stream(d.mux, nullptr);
  d.frame = ff.av_frame_alloc();
  d.packet = ff.av_packet_alloc();
  if (d.enc == nullptr || d.stream == nullptr || d.frame == nullptr ||
      d.packet == nullptr)
    return no("no memory");
  d.enc->sample_rate = config.sample_rate;
  d.enc->sample_fmt = opus ? AV_SAMPLE_FMT_FLT : AV_SAMPLE_FMT_FLTP;
  d.enc->time_base = AVRational{1, config.sample_rate};
  if (config.bit_rate > 0)
    d.enc->bit_rate = config.bit_rate;
#if ACL_FF_CH_LAYOUT
  ff.av_channel_layout_default(&d.enc->ch_layout, config.channels);
#else
  d.enc->channels = config.channels;
  d.enc->channel_layout =
      std::uint64_t(ff.av_get_default_channel_layout(config.channels));
#endif
  if ((d.mux->oformat->flags & AVFMT_GLOBALHEADER) != 0)
    d.enc->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
  if (const int rc = ff.avcodec_open2(d.enc, codec, nullptr); rc < 0)
    return no(ff_error("the encoder did not start", rc));
  if (d.enc->frame_size > 0)
    d.step = d.enc->frame_size;

  d.frame->nb_samples = d.step;
  d.frame->format = d.enc->sample_fmt;
  d.frame->sample_rate = config.sample_rate;
#if ACL_FF_CH_LAYOUT
  int rc = ff.av_channel_layout_copy(&d.frame->ch_layout, &d.enc->ch_layout);
  if (rc < 0)
    return no(ff_error("no memory", rc));
  rc = ff.av_frame_get_buffer(d.frame, 0);
#else
  d.frame->channels = config.channels;
  d.frame->channel_layout = d.enc->channel_layout;
  int rc = ff.av_frame_get_buffer(d.frame, 0);
#endif
  if (rc < 0)
    return no(ff_error("no memory", rc));
  d.stream->time_base = d.enc->time_base;
  if (rc = ff.avcodec_parameters_from_context(d.stream->codecpar, d.enc);
      rc < 0)
    return no(ff_error("no memory", rc));
  if (rc = ff.avformat_write_header(d.mux, nullptr); rc < 0)
    return no(ff_error("the file was not started", rc));
  d.header = true;
  d.spare.reserve(std::size_t(d.step) * std::size_t(d.channels));
  return w;
}

bool AudioFileWriter::write(const std::int16_t* pcm, int frames) {
  Impl& d = *d_;
  const auto ch = std::size_t(d.channels);
  const std::size_t step = std::size_t(d.step) * ch;
  std::size_t left = std::size_t(std::max(frames, 0)) * ch;
  while (!d.failed && left > 0) {
    if (d.spare.empty() && left >= step) {
      d.encode_pcm(pcm, d.step);
      pcm += step;
      left -= step;
      continue;
    }
    const std::size_t take = std::min(left, step - d.spare.size());
    d.spare.insert(d.spare.end(), pcm, pcm + take);
    pcm += take;
    left -= take;
    if (d.spare.size() == step) {
      d.encode_pcm(d.spare.data(), d.step);
      d.spare.clear();
    }
  }
  return !d.failed;
}

bool AudioFileWriter::finish() {
  Impl& d = *d_;
  if (!d.header)
    return false;
  const Ff& ff = ffmpeg();
  if (!d.failed && !d.spare.empty())
    d.encode_pcm(d.spare.data(), static_cast<int>(d.spare.size()) / d.channels);
  d.spare.clear();
  if (!d.failed)
    d.encode(nullptr);
  d.header = false;
  if (const int rc = ff.av_write_trailer(d.mux); rc < 0)
    d.fail(ff_error("the file was not finished", rc));
  ff.avio_flush(d.io);
  if (d.io->error < 0)
    d.fail(ff_error("the file was not finished", d.io->error));
  d.close();
  return !d.failed;
}

std::int64_t AudioFileWriter::bytes() const noexcept {
  return std::max(d_->size, d_->sound);
}

}  // namespace acl::media

#else  // !ACL_HAVE_FFMPEG

namespace acl::media {
struct AudioFileWriter::Impl {};
AudioFileWriter::AudioFileWriter() = default;
AudioFileWriter::~AudioFileWriter() = default;
std::unique_ptr<AudioFileWriter> AudioFileWriter::create(const AudioFileConfig&,
                                                         int,
                                                         std::string* error) {
  *error = "a4l was built without FFmpeg";
  return nullptr;
}
bool AudioFileWriter::write(const std::int16_t*, int) {
  return false;
}
bool AudioFileWriter::finish() {
  return false;
}
std::int64_t AudioFileWriter::bytes() const noexcept {
  return 0;
}
}  // namespace acl::media

#endif  // ACL_HAVE_FFMPEG
