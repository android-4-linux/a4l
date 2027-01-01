// SPDX-License-Identifier: Apache-2.0
// Provenance: see dma_codec.h. No GPL-3.0 sources.

#include "media/dma_codec.h"

#if ACL_HAVE_DMABUF_CODEC

#include <dirent.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <utility>
#include <vector>

#include "log/log.h"
#include "log/shutdown.h"
#include "media/h264_color.h"
#include "media/read_hold.h"
#include "parse/h265/nal.h"
#include "parse/h265/sps.h"
#include "src/dma_decoder.h"
#include "src/dma_decoder_factory.h"

#ifndef V4L2_PIX_FMT_HEVC_SLICE
#define V4L2_PIX_FMT_HEVC_SLICE v4l2_fourcc('S', '2', '6', '5')
#endif

namespace acl::media {
namespace {

constexpr const char* kTag = "acl.media.dma";

// Access units kept until their frame comes out, to send again to the decoder
// that replaces one the stream outgrew. Units that never yield a frame fall
// off the front.
constexpr std::size_t kMaxInFlight = 32;
constexpr std::size_t kMaxInFlightBytes = std::size_t{16} << 20;
// A stream that keeps changing geometry before a frame comes out is not one
// a decoder is going to settle on.
constexpr int kMaxRebuildsWithoutFrame = 3;
constexpr std::size_t kMaxSpare = 8;
// After the end of the stream: how long without a frame until those still owed
// are given up on, and how many frames may be in use then (ended()).
constexpr std::chrono::milliseconds kGiveUpOnOwed{500};
constexpr std::uint32_t kFewFramesOut = 4;

std::uint32_t fourcc_for_mime(const std::string& mime) {
  if (mime == "video/avc")
    return V4L2_PIX_FMT_H264;
  if (mime == "video/hevc")
    return V4L2_PIX_FMT_HEVC;
  if (mime == "video/x-vnd.on2.vp8")
    return V4L2_PIX_FMT_VP8;
  if (mime == "video/x-vnd.on2.vp9")
    return V4L2_PIX_FMT_VP9;
  return 0;
}

int xioctl(int fd, unsigned long req, void* arg) {
  int r;
  do {
    r = ::ioctl(fd, req, arg);
  } while (r < 0 && errno == EINTR);
  return r;
}

// The lowest-numbered /dev/videoN that is a memory-to-memory device taking
// `fourcc` as its input: a decoder for it. Empty if there is none. Opening a
// node to ask what it is starts nothing on it.
std::string find_m2m_decoder(std::uint32_t fourcc) {
  std::vector<int> nodes;
  if (DIR* dir = ::opendir("/dev")) {
    while (const dirent* e = ::readdir(dir)) {
      if (std::strncmp(e->d_name, "video", 5) != 0)
        continue;
      char* end = nullptr;
      const long n = std::strtol(e->d_name + 5, &end, 10);
      if (end != e->d_name + 5 && *end == '\0' && n >= 0 && n < 4096)
        nodes.push_back(static_cast<int>(n));
    }
    ::closedir(dir);
  }
  std::sort(nodes.begin(), nodes.end());
  for (const int n : nodes) {
    const std::string path = "/dev/video" + std::to_string(n);
    const int fd = ::open(path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
      continue;
    bool found = false;
    v4l2_capability cap{};
    if (xioctl(fd, VIDIOC_QUERYCAP, &cap) == 0) {
      const std::uint32_t caps = (cap.capabilities & V4L2_CAP_DEVICE_CAPS) != 0
                                     ? cap.device_caps
                                     : cap.capabilities;
      std::uint32_t type = 0;
      if ((caps & V4L2_CAP_VIDEO_M2M_MPLANE) != 0)
        type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
      else if ((caps & V4L2_CAP_VIDEO_M2M) != 0)
        type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
      for (std::uint32_t i = 0; type != 0 && i < 64 && !found; ++i) {
        v4l2_fmtdesc desc{};
        desc.index = i;
        desc.type = type;
        if (xioctl(fd, VIDIOC_ENUM_FMT, &desc) != 0)
          break;
        found = desc.pixelformat == fourcc;
      }
    }
    ::close(fd);
    if (found)
      return path;
  }
  return {};
}

}  // namespace

struct DmaCodec::Impl {
  // What a frame handed out needs to give its buffer back: the decoder, and
  // which decoder it was. A frame outlives a decoder that was replaced or
  // destroyed; its buffer then has nowhere to go back to.
  struct Shared {
    std::mutex mu;
    std::unique_ptr<v4l2wc::IDmaDecoder> dec;
    // Written under mu. Read without it by a frame being dropped, so that a
    // frame of a decoder already replaced does not wait behind the lock while
    // that decoder is torn down: the thread dropping it may be the one that
    // presents.
    std::atomic<std::uint64_t> generation{0};
    std::uint32_t frames_out = 0;
    // Set, under mu, when the process is ending: the decoder has been closed
    // and is not made again.
    bool closed = false;
  };
  struct Token {
    std::shared_ptr<Shared> shared;
    std::uint64_t generation = 0;
    std::uint32_t index = 0;
    // The frame's own descriptors: plane 0's, and those of planes kept in
    // buffers of their own.
    gfx::DmabufFrame fds;
    ~Token() {
      if (shared->generation.load() == generation) {
        std::lock_guard<std::mutex> lock(shared->mu);
        if (shared->generation.load() == generation && shared->dec != nullptr) {
          shared->dec->Release(index);
          --shared->frames_out;
        }
      }
      gfx::close_frame(&fds);
    }
  };
  struct Unit {
    std::int64_t pts = 0;
    std::vector<std::uint8_t> data;
  };

  std::shared_ptr<Shared> shared = std::make_shared<Shared>();
  Factory factory;
  std::vector<std::uint8_t> csd;
  bool csd_due = true;
  std::uint32_t width = 0, height = 0;  // as configured: the picture's size
  std::vector<std::uint8_t> scratch;    // csd + access unit
  std::deque<Unit> in_flight;           // sent, frame not yet out
  std::size_t in_flight_bytes = 0;
  std::vector<std::vector<std::uint8_t>> spare;  // buffers of units done
  std::deque<Unit> replay;      // to send to a replacement decoder
  bool change_pending = false;  // the stream outgrew the decoder
  int rebuilds_without_frame = 0;
  bool announced = false;
  // The end of the stream. The engines do not say when the last frame is out,
  // so the frames still owed are counted; ended() has the rest.
  bool drained = false;
  std::uint64_t owed = 0;
  std::chrono::steady_clock::time_point last_progress{};
  // Frames taken from the decoder ahead of receive_frame(), which hands them
  // out first. Released or forgotten before their decoder is flushed or
  // replaced.
  std::deque<v4l2wc::V4l2DmaFrame> early;

  // This decoder in the list of devices closed before the process exits.
  std::uint64_t stop_token = 0;
  // Closes the decoder's device on the calling thread, as ~DmaCodec does.
  // Frames still in use keep their memory and find no decoder to return to.
  static void close_for_exit(void* self) {
    auto* shared = static_cast<Shared*>(self);
    std::unique_ptr<v4l2wc::IDmaDecoder> dec;
    {
      std::lock_guard<std::mutex> lock(shared->mu);
      shared->closed = true;
      ++shared->generation;
      dec = std::move(shared->dec);
    }
  }

  // Everything below runs with shared->mu held.

  // Takes the finished frames, ahead of sending a picture: the VA-API engines
  // keep one, and the next picture's takes its place.
  void take_finished() {
    v4l2wc::V4l2DmaFrame f;
    while (shared->dec->Acquire(&f))
      early.push_back(f);
  }
  bool next_frame(v4l2wc::V4l2DmaFrame* f) {
    if (early.empty())
      return shared->dec->Acquire(f);
    *f = early.front();
    early.pop_front();
    return true;
  }
  bool rebuild() {
    ++shared->generation;
    shared->frames_out = 0;
    early.clear();
    shared->dec.reset();
    if (shared->closed)
      return false;
    shared->dec = factory();
    return shared->dec != nullptr;
  }
  // A unit's buffer is kept for the next unit: one is remembered for every
  // frame, and allocating each would be the only allocation per frame here.
  void recycle(Unit& u) {
    in_flight_bytes -= u.data.size();
    if (spare.size() < kMaxSpare)
      spare.push_back(std::move(u.data));
  }
  void remember(const std::uint8_t* data, std::size_t size, std::int64_t pts) {
    if (size > kMaxInFlightBytes)
      return;
    Unit u;
    u.pts = pts;
    if (!spare.empty()) {
      u.data = std::move(spare.back());
      spare.pop_back();
    }
    u.data.assign(data, data + size);
    in_flight.push_back(std::move(u));
    in_flight_bytes += size;
    while (in_flight.size() > kMaxInFlight ||
           in_flight_bytes > kMaxInFlightBytes) {
      recycle(in_flight.front());
      in_flight.pop_front();
    }
  }
  void forget(std::int64_t pts) {
    for (auto it = in_flight.begin(); it != in_flight.end(); ++it) {
      if (it->pts == pts) {
        recycle(*it);
        in_flight.erase(it);
        return;
      }
    }
  }
  // Sends what the replaced decoder had not finished. False on an error.
  bool pump_replay() {
    while (!replay.empty()) {
      take_finished();
      Unit& u = replay.front();
      const v4l2wc::SubmitResult r = shared->dec->SubmitBitstream(
          u.data.data(), u.data.size(), static_cast<std::uint64_t>(u.pts));
      if (r == v4l2wc::SubmitResult::kTryAgain)
        return true;
      if (r == v4l2wc::SubmitResult::kError)
        return false;
      if (r == v4l2wc::SubmitResult::kSourceChange) {
        change_pending = true;
        return true;
      }
      in_flight_bytes += u.data.size();
      in_flight.push_back(std::move(u));
      replay.pop_front();
    }
    return true;
  }
  // Replaces the decoder after a change of geometry and queues what it had
  // not finished. The stream carries its new parameter sets itself, so the
  // configured ones are not sent again.
  bool replace_for_change() {
    change_pending = false;
    if (++rebuilds_without_frame > kMaxRebuildsWithoutFrame)
      return false;
    // In stream order: what the decoder took and did not finish, then what
    // an earlier replacement was still owed.
    std::deque<Unit> owed = std::move(in_flight);
    for (Unit& u : replay)
      owed.push_back(std::move(u));
    replay = std::move(owed);
    in_flight.clear();
    in_flight_bytes = 0;
    log::i(kTag, "the stream changed geometry: new decoder, {} unit(s) resent",
           replay.size());
    csd_due = false;
    return rebuild();
  }
};

DmaCodec::DmaCodec() : d_(std::make_unique<Impl>()) {}

DmaCodec::~DmaCodec() {
  // Off the shutdown list first: that waits out a close the thread ending the
  // process has begun, which uses the lock taken below.
  shutdown::remove(d_->stop_token);
  // The decoder goes now, on this thread. Frames still in use keep their
  // memory through their own descriptors and find no decoder to return to.
  std::unique_ptr<v4l2wc::IDmaDecoder> dec;
  {
    std::lock_guard<std::mutex> lock(d_->shared->mu);
    ++d_->shared->generation;
    dec = std::move(d_->shared->dec);
  }
}

std::unique_ptr<DmaCodec> DmaCodec::with_factory(Factory factory,
                                                 const std::uint8_t* csd,
                                                 std::size_t csd_size,
                                                 std::string* error) {
  auto codec = std::unique_ptr<DmaCodec>(new DmaCodec());
  Impl* d = codec->d_.get();
  d->factory = std::move(factory);
  if (csd != nullptr && csd_size > 0)
    d->csd.assign(csd, csd + csd_size);
  {
    std::lock_guard<std::mutex> lock(d->shared->mu);
    if (!d->factory || !d->rebuild()) {
      if (error)
        *error = "no hardware decode engine";
      return nullptr;
    }
  }
  // Closed by a4l before the process exits, not by the kernel after. Added
  // with the lock let go: a process already closing closes this at once.
  d->stop_token = shutdown::add(&Impl::close_for_exit, d->shared.get());
  return codec;
}

namespace {
// The deeper of luma and chroma bit depth and the chroma_format_idc of the
// first H.264 or HEVC SPS in the Annex-B bytes. False where there is none.
bool sps_format(const std::string& mime,
                const std::uint8_t* annexb,
                std::size_t size,
                std::uint32_t* depth,
                std::uint32_t* chroma) {
  if (annexb == nullptr || size == 0)
    return false;
  if (mime == "video/avc") {
    H264Format f;
    if (!h264_format(annexb, size, &f))
      return false;
    *depth = std::max(f.bit_depth_luma, f.bit_depth_chroma);
    *chroma = f.chroma_format_idc;
    return true;
  }
  if (mime == "video/hevc") {
    for (const auto& n : v4l2wc::h265::ParseAnnexB(annexb, size)) {
      v4l2wc::h265::Sps sps;
      if (n.type == v4l2wc::h265::NalUnitType::kSpsNut &&
          v4l2wc::h265::ParseSps(n.rbsp.data(), n.rbsp.size(), &sps)) {
        *depth =
            std::max<std::uint32_t>(sps.bit_depth_luma, sps.bit_depth_chroma);
        *chroma = sps.chroma_format_idc;
        return true;
      }
    }
  }
  return false;
}
}  // namespace

std::uint32_t DmaCodec::bit_depth(const std::string& mime,
                                  const std::uint8_t* annexb,
                                  std::size_t size) {
  std::uint32_t depth = 0, chroma = 0;
  return sps_format(mime, annexb, size, &depth, &chroma) ? depth : 0;
}

int DmaCodec::chroma_format(const std::string& mime,
                            const std::uint8_t* annexb,
                            std::size_t size) {
  std::uint32_t depth = 0, chroma = 0;
  return sps_format(mime, annexb, size, &depth, &chroma)
             ? static_cast<int>(chroma)
             : -1;
}

std::unique_ptr<DmaCodec> DmaCodec::configure(const std::string& mime,
                                              const std::uint8_t* csd,
                                              std::size_t csd_size,
                                              int width,
                                              int height,
                                              std::string* error,
                                              std::uint32_t bit_depth) {
  const std::uint32_t fourcc = fourcc_for_mime(mime);
  if (fourcc == 0) {
    if (error)
      *error = "no hardware decode engine for " + mime;
    return nullptr;
  }
  // The V4L2 engines default to the Raspberry Pi's node numbers. Ask the
  // nodes instead; ACL_VIDEO_DEVICE names one outright.
  std::string m2m;
  std::string stateless;
  if (const char* named = std::getenv("ACL_VIDEO_DEVICE")) {
    m2m = named;
    stateless = named;
  } else {
    m2m = find_m2m_decoder(fourcc);
    if (fourcc == V4L2_PIX_FMT_HEVC)
      stateless = find_m2m_decoder(V4L2_PIX_FMT_HEVC_SLICE);
  }
  const auto w = static_cast<std::uint32_t>(std::clamp(width, 0, 16384));
  const auto h = static_cast<std::uint32_t>(std::clamp(height, 0, 16384));
  auto codec = with_factory(
      [fourcc, w, h, m2m, stateless, bit_depth] {
        v4l2wc::DmaDecoderConfig config;
        config.codec_fourcc = fourcc;
        config.coded_width = w;
        config.coded_height = h;
        config.bit_depth = bit_depth;
        config.v4l2_device = m2m.empty() ? nullptr : m2m.c_str();
        config.v4l2_hevc_device =
            stateless.empty() ? nullptr : stateless.c_str();
        // One buffer where the decoder has the choice: half the descriptors
        // a frame holds and sends.
        config.one_buffer_frames = true;
        return v4l2wc::CreateDmaDecoder(config);
      },
      csd, csd_size, error);
  if (codec != nullptr) {
    codec->d_->width = w;
    codec->d_->height = h;
    log::i(kTag, "decoder configured {} {}x{}{}", mime, w, h,
           bit_depth > 8 ? fmt::format(" {}-bit", bit_depth) : "");
  }
  return codec;
}

int DmaCodec::send_packet(const std::uint8_t* data,
                          std::size_t size,
                          std::int64_t pts_us,
                          std::string* error) {
  Impl* d = d_.get();
  auto err = [&](const char* m) {
    if (error)
      *error = m;
    return -1;
  };
  std::lock_guard<std::mutex> lock(d->shared->mu);
  v4l2wc::IDmaDecoder* dec = d->shared->dec.get();
  if (dec == nullptr)
    return err("the decoder could not be rebuilt");
  // receive_frame() hands out the old decoder's last frames, replaces it and
  // sends what it had not finished. Until then nothing new goes in.
  if (d->change_pending || !d->replay.empty())
    return 1;
  if (data == nullptr || size == 0) {
    dec->Drain();
    d->drained = true;
    d->last_progress = std::chrono::steady_clock::now();
    return 0;
  }
  d->take_finished();
  const std::uint8_t* unit = data;
  std::size_t unit_size = size;
  if (d->csd_due && !d->csd.empty()) {
    d->scratch.assign(d->csd.begin(), d->csd.end());
    d->scratch.insert(d->scratch.end(), data, data + size);
    unit = d->scratch.data();
    unit_size = d->scratch.size();
  }
  switch (dec->SubmitBitstream(unit, unit_size,
                               static_cast<std::uint64_t>(pts_us))) {
    case v4l2wc::SubmitResult::kOk:
      d->csd_due = false;
      d->drained = false;
      ++d->owed;
      d->remember(data, size, pts_us);
      return 0;
    case v4l2wc::SubmitResult::kTryAgain:
      return 1;
    case v4l2wc::SubmitResult::kSourceChange:
      d->change_pending = true;
      return 1;
    case v4l2wc::SubmitResult::kError:
      break;
  }
  return err("the decoder refused an access unit");
}

int DmaCodec::receive_frame(gfx::DmabufFrame* out,
                            std::int64_t* pts_us,
                            std::string* error) {
  Impl* d = d_.get();
  auto err = [&](const char* m) {
    if (error)
      *error = m;
    return -1;
  };
  if (out == nullptr)
    return err("null out");
  gfx::DmabufFrame frame{};
  {
    std::lock_guard<std::mutex> lock(d->shared->mu);
    Impl::Shared* s = d->shared.get();
    if (s->dec == nullptr)
      return err("the decoder could not be rebuilt");
    v4l2wc::V4l2DmaFrame f;
    bool have = d->next_frame(&f);
    // The second pass is for a change of geometry found by the first: with
    // the old decoder's frames all out, its replacement is driven at once.
    for (int pass = 0; pass < 2 && !have; ++pass) {
      if (d->change_pending && !d->replace_for_change())
        return err("the decoder could not follow a change of geometry");
      if (!d->pump_replay())
        return err("the decoder refused an access unit");
      switch (s->dec->Drive()) {
        case v4l2wc::DriveResult::kOk:
          break;
        case v4l2wc::DriveResult::kSourceChange:
          d->change_pending = true;
          break;
        case v4l2wc::DriveResult::kError:
          return err("the decoder failed");
      }
      have = d->next_frame(&f);
      if (!d->change_pending)
        break;
    }
    if (!have)
      return 0;
    d->forget(static_cast<std::int64_t>(f.timestamp));
    d->rebuilds_without_frame = 0;
    if (d->owed > 0)
      --d->owed;
    d->last_progress = std::chrono::steady_clock::now();

    // The planes are in one dma-buf or in one each; either way every plane
    // names a buffer, and has to fit the one it names. The buffer reaches the
    // picture's bottom right corner.
    const std::uint64_t buffer_w = std::uint64_t{f.crop_x} + f.width;
    const std::uint64_t buffer_h = std::uint64_t{f.crop_y} + f.height;
    bool sane = f.num_planes >= 1 &&
                f.num_planes <= gfx::DmabufFrame::kMaxPlanes && f.width > 0 &&
                f.height > 0 && buffer_w <= 16384 && buffer_h <= 16384;
    std::uint64_t sizes[gfx::DmabufFrame::kMaxPlanes] = {};
    gfx::DmabufFrame borrowed;
    for (std::uint32_t i = 0; sane && i < f.num_planes; ++i) {
      sane = f.fds[i] >= 0 && f.pitches[i] > 0;
      if (!sane)
        break;
      const off_t size = ::lseek(f.fds[i], 0, SEEK_END);
      sizes[i] = size > 0 ? static_cast<std::uint64_t>(size) : 0;
      sane = sizes[i] == 0 || f.offsets[i] < sizes[i];
      if (i == 0)
        borrowed.fd = f.fds[0];
      else if (f.fds[i] != f.fds[0])
        borrowed.planes[i].fd = f.fds[i];
    }
    // Linear NV12 is checked in full: a compositor that is handed rows its
    // buffer does not hold ends the connection.
    if (sane && f.drm_fourcc == V4L2_PIX_FMT_NV12 && f.modifier == 0) {
      sane = f.num_planes == 2;
      for (std::uint32_t i = 0; sane && i < 2; ++i) {
        const std::uint64_t rows = i == 0 ? buffer_h : (buffer_h + 1) / 2;
        sane =
            f.pitches[i] >= buffer_w &&
            (sizes[i] == 0 || f.offsets[i] + f.pitches[i] * rows <= sizes[i]);
      }
    }
    if (!sane) {
      s->dec->Release(f.capture_index);
      return err("a decoded frame does not fit the buffers it names");
    }
    borrowed.plane_count = f.num_planes;
    // The frame's own descriptors, so that it outlives the decoder.
    if (!gfx::dup_frame(borrowed, &frame)) {
      s->dec->Release(f.capture_index);
      return err("out of file descriptors for a decoded frame");
    }
    // An engine that reports its coded size (640x368 for a 640x360
    // picture) would show the padding. Within one coding block of the
    // configured size, the configured size is the picture. One that says
    // where the picture starts reports the picture.
    constexpr std::uint32_t kBlock = 64;
    const bool padded = f.crop_x == 0 && f.crop_y == 0 && d->width > 0 &&
                        d->height > 0 && f.width >= d->width &&
                        f.width - d->width < kBlock && f.height >= d->height &&
                        f.height - d->height < kBlock;
    frame.width = padded ? d->width : f.width;
    frame.height = padded ? d->height : f.height;
    frame.crop_x = f.crop_x;
    frame.crop_y = f.crop_y;
    frame.drm_format = f.drm_fourcc;
    frame.modifier = f.modifier;
    frame.modifier_tiled = f.modifier != 0;
    frame.yuv_matrix = f.matrix_coefficients;
    frame.yuv_full_range = f.video_full_range;
    frame.plane_count = f.num_planes;
    for (std::uint32_t i = 0; i < f.num_planes; ++i) {
      frame.planes[i].offset = f.offsets[i];
      frame.planes[i].stride = f.pitches[i];
    }
    frame.mem_size = sizes[0];
    auto token = std::make_shared<Impl::Token>();
    token->shared = d->shared;
    token->generation = s->generation.load();
    token->index = f.capture_index;
    token->fds = frame;  // the descriptors only: frame.hold is not set yet
    ++s->frames_out;
    frame.hold = hold_until_read(frame, std::move(token));
    if (pts_us != nullptr)
      *pts_us = static_cast<std::int64_t>(f.timestamp);
    if (!d->announced) {
      d->announced = true;
      log::i(kTag,
             "frames {}x{}: the decoder's own dma-bufs, no copy ({} in "
             "its pool{})",
             frame.width, frame.height, s->dec->PoolSize(),
             frame.one_buffer() ? "" : ", a buffer per plane");
    }
  }
  // Outside the lock: this drops the caller's previous frame, whose buffer
  // goes back to the decoder under it.
  *out = std::move(frame);
  return 1;
}

bool DmaCodec::ended() {
  Impl* d = d_.get();
  std::lock_guard<std::mutex> lock(d->shared->mu);
  if (!d->drained || d->change_pending || !d->replay.empty())
    return false;
  if (d->owed == 0)
    return true;
  // Some units make no frame: parameter sets alone, the second field of a
  // picture, a picture that refers to one before the first. Their frames are
  // given up on after a while, unless the frames in use are many enough to be
  // what the decoder waits for.
  return d->shared->frames_out <= kFewFramesOut &&
         std::chrono::steady_clock::now() - d->last_progress >= kGiveUpOnOwed;
}

void DmaCodec::flush() {
  Impl* d = d_.get();
  std::lock_guard<std::mutex> lock(d->shared->mu);
  d->in_flight.clear();
  d->in_flight_bytes = 0;
  d->replay.clear();
  d->change_pending = false;
  d->rebuilds_without_frame = 0;
  d->drained = false;
  d->owed = 0;
  d->csd_due = true;
  if (d->shared->dec == nullptr)
    return;
  for (const v4l2wc::V4l2DmaFrame& f : d->early)
    d->shared->dec->Release(f.capture_index);
  d->early.clear();
  // An engine's flush takes every buffer back, so it is for when none is in
  // use. A frame on screen is still in use: the decoder is replaced, and
  // that frame keeps its memory.
  if (d->shared->frames_out == 0)
    d->shared->dec->Flush();
  else if (!d->rebuild())
    log::w(kTag, "no decoder after a flush");
}

}  // namespace acl::media

#endif  // ACL_HAVE_DMABUF_CODEC
