// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l; libcamera's public C++ API (Camera, Request,
// FrameBufferAllocator, ColorSpace, controls::FrameDurationLimits); dma-buf
// uapi (linux/dma-buf.h, DMA_BUF_IOCTL_SYNC). No GPL-3.0 sources.

#include "svc/camera/preview.h"

#include "acl_config.h"

#if ACL_HAVE_LIBCAMERA

#include <libcamera/camera.h>
#include <libcamera/control_ids.h>
#include <libcamera/formats.h>
#include <libcamera/framebuffer_allocator.h>
#include <libcamera/request.h>
#include <libcamera/stream.h>
#include <linux/dma-buf.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

#include "log/log.h"
#include "svc/camera/picture.h"
#if ACL_HAVE_GL
#include "gfx/sw_frame_pool.h"
#endif

namespace acl::svc::camera {
namespace {

constexpr const char* kTag = "acl.svc.camera";

// Buffers the camera captures into. A surface keeps the frame it shows and
// may have the next in flight; the camera needs two or three to run in.
constexpr unsigned kBuffers = 6;
// A photo's: how long the exposure is given to settle where the camera does
// not say, and how long the camera is given for a frame.
constexpr std::chrono::milliseconds kSettle{1000};
constexpr std::chrono::seconds kStillWait{5};

// Row alignment a GPU takes a linear frame at: an AMD one wants 256 bytes,
// the ones beside a phone's or board's camera 64. A frame with other rows is
// copied into a buffer the GPU made.
#if defined(__x86_64__)
constexpr unsigned kImportStride = 256;
#else
constexpr unsigned kImportStride = 64;
#endif

// One captured buffer in this process's memory, mapped when first read.
class Mapping {
 public:
  Mapping() = default;
  ~Mapping() {
    for (const auto& [fd, m] : maps_)
      ::munmap(m.first, m.second);
  }
  Mapping(const Mapping&) = delete;
  Mapping& operator=(const Mapping&) = delete;

  // The planes' addresses; false when one cannot be mapped.
  bool open(const libcamera::FrameBuffer& fb,
            std::array<const std::uint8_t*, 2>* planes) {
    const auto& ps = fb.planes();
    std::map<int, std::size_t> ends;
    for (const auto& p : ps) {
      std::size_t& end = ends[p.fd.get()];
      end = std::max(end, std::size_t{p.offset} + p.length);
    }
    for (const auto& [fd, end] : ends) {
      if (maps_.count(fd) != 0)
        continue;
      void* at = ::mmap(nullptr, end, PROT_READ, MAP_SHARED, fd, 0);
      if (at == MAP_FAILED)
        return false;
      maps_[fd] = {at, end};
    }
    for (std::size_t i = 0; i < planes->size() && i < ps.size(); ++i)
      (*planes)[i] =
          static_cast<const std::uint8_t*>(maps_[ps[i].fd.get()].first) +
          ps[i].offset;
    return true;
  }

  // Around each read, so that the processor sees what the camera wrote.
  void sync(std::uint64_t edge) const {
    for (const auto& [fd, m] : maps_) {
      dma_buf_sync s{DMA_BUF_SYNC_READ | edge};
      ::ioctl(fd, DMA_BUF_IOCTL_SYNC, &s);
    }
  }

 private:
  std::map<int, std::pair<void*, std::size_t>> maps_;
};

}  // namespace

// The Preview's. A frame held somewhere keeps its buffer's memory and not this,
// which has the camera, and with it libcamera's manager and all its devices: a
// view keeps the last frame it was given for as long as it is there.
struct Preview::Impl : std::enable_shared_from_this<Preview::Impl> {
  std::shared_ptr<libcamera::Camera> camera;
  std::unique_ptr<libcamera::FrameBufferAllocator> allocator;
  libcamera::Stream* stream = nullptr;
  std::vector<std::unique_ptr<libcamera::Request>> requests;
  std::map<const libcamera::Request*, Mapping> mappings;  // the worker's

  // The frames' layout. Set before the camera starts.
  unsigned width = 0, height = 0;
  unsigned stride = 0;
  bool yuyv = false;
  bool yv12 = false;
  bool copy = false;  // to a buffer of `pool` before it is shown
  bool still = false;
  std::uint8_t matrix = 2;
  bool full_range = false;
  PreviewClient client;

  std::mutex mu;
  std::condition_variable cv;
  bool running = false;                // guarded by mu
  libcamera::Request* next = nullptr;  // the newest frame; guarded by mu
  Feed feed;                           // guarded by mu
  std::uint16_t turn = 0;              // guarded by mu
  bool mirror = false;                 // guarded by mu
  std::thread worker;

  // The worker's.
#if ACL_HAVE_GL
  std::shared_ptr<gfx::SwFramePool> pool;
  bool pool_failed = false;
#endif
  std::vector<std::uint8_t> packed;
  bool said_unmapped = false;
  bool picture_taken = false;
  unsigned frames = 0;
  std::chrono::steady_clock::time_point first_frame;
  std::atomic<bool> closing{false};  // ~Preview runs

  // libcamera's thread: a frame is there. It is handed to the worker, in
  // place of one the worker has not come to.
  void completed(libcamera::Request* r) {
    std::lock_guard<std::mutex> lk(mu);
    if (!running || r->status() == libcamera::Request::RequestCancelled)
      return;
    const auto& meta = r->buffers().begin()->second->metadata();
    if (meta.status != libcamera::FrameMetadata::FrameSuccess) {
      queue_again(r);
      return;
    }
    if (next != nullptr)
      queue_again(next);
    next = r;
    cv.notify_one();
  }

  // Under mu.
  void queue_again(libcamera::Request* r) {
    r->reuse(libcamera::Request::ReuseBuffers);
    if (const int rc = camera->queueRequest(r); rc != 0)
      log::w(kTag, "preview: a buffer was not queued ({})", rc);
  }

  // The last holder of a frame has let it go. Any thread.
  void give_back(libcamera::Request* r) {
    std::lock_guard<std::mutex> lk(mu);
    if (running)
      queue_again(r);
  }

  void run() {
    if (client.thread_begin)
      client.thread_begin();
    for (;;) {
      libcamera::Request* r = nullptr;
      Feed to;
      gfx::DmabufFrame frame{};
      {
        std::unique_lock<std::mutex> lk(mu);
        const auto ready = [this] { return !running || next != nullptr; };
        if (!still)
          cv.wait(lk, ready);
        else if (!cv.wait_for(lk, kStillWait, ready))
          running = false;  // the camera gives nothing
        if (!running)
          break;
        r = std::exchange(next, nullptr);
        to = feed;
        frame.turn = turn;
        frame.mirror = mirror;
      }
      if (still) {
        if (!settled(*r)) {
          give_back(r);
          continue;
        }
        {
          std::lock_guard<std::mutex> lk(mu);
          running = false;
        }
        // Read before the camera stops: `r` is its last frame.
        picture_taken = take(r);
        break;
      }
      deliver(r, to, std::move(frame));
    }
    if (still && !closing) {
      camera->stop();  // ~Preview does it again, to no effect
      if (picture_taken) {
        const Picture pic = picture(
            {packed.data(), packed.data() + std::size_t{stride} * height});
        client.still(&pic, matrix, full_range);
      } else {
        client.still(nullptr, 0, false);
      }
    }
    if (client.thread_end)
      client.thread_end();
  }

  // Whether the exposure has settled by frame `r`: as the camera says it, or
  // after as long as one that does not say is given.
  bool settled(const libcamera::Request& r) {
    const auto now = std::chrono::steady_clock::now();
    if (frames++ == 0)
      first_frame = now;
    if (now - first_frame >= kSettle)
      return true;
    // The first frames may carry the state of before.
    const auto ae = r.metadata().get(libcamera::controls::AeState);
    return frames > 4 && ae && *ae == libcamera::controls::AeStateConverged;
  }

  // Copies the photo out of `r`. A camera's memory may not be cached, and is
  // then read many times faster whole than a byte at a time.
  bool take(libcamera::Request* r) {
    std::array<const std::uint8_t*, 2> at{};
    Mapping& m = mappings[r];
    if (!m.open(*r->buffers().begin()->second, &at)) {
      log::w(kTag, "photo: the camera's buffers cannot be read");
      return false;
    }
    const std::size_t luma = std::size_t{stride} * height;
    const std::size_t chroma =
        yuyv ? 0 : std::size_t{stride} * ((height + 1) / 2);
    packed.resize(luma + chroma);
    m.sync(DMA_BUF_SYNC_START);
    std::memcpy(packed.data(), at[0], luma);
    if (chroma != 0)
      std::memcpy(packed.data() + luma, at[1], chroma);
    m.sync(DMA_BUF_SYNC_END);
    return true;
  }

  Picture picture(const std::array<const std::uint8_t*, 2>& at) const {
    Picture pic;
    pic.width = width;
    pic.height = height;
    pic.y = at[0];
    pic.y_stride = stride;
    if (!yuyv) {
      pic.uv = at[1];
      pic.uv_stride = stride;
    }
    return pic;
  }

  void deliver(libcamera::Request* r, const Feed& to, gfx::DmabufFrame frame) {
    const libcamera::FrameBuffer& fb = *r->buffers().begin()->second;
    // The buffer is the camera's again once this and every copy is gone, if the
    // preview still runs then. Its memory is there until then, by its fds.
    std::vector<libcamera::SharedFD> fds;
    for (const auto& p : fb.planes())
      fds.push_back(p.fd);
    frame.hold = std::shared_ptr<void>(
        r, [preview = weak_from_this(), r, fds = std::move(fds)](void*) {
          if (const auto self = preview.lock())
            self->give_back(r);
        });
    const auto ts = static_cast<std::int64_t>(fb.metadata().timestamp);
    const bool bytes = client.wants_bytes && client.wants_bytes();
    const bool focus = client.focus && client.focus->wants_frame();
    const bool whole = client.frame && client.frame(ts) && client.picture;
    if (bytes || focus || whole || (to && copy)) {
      Mapping& m = mappings[r];
      std::array<const std::uint8_t*, 2> at{};
      if (!m.open(fb, &at)) {
        if (!std::exchange(said_unmapped, true))
          log::w(kTag, "preview: the camera's buffers cannot be read");
        return;
      }
      const Picture pic = picture(at);
      m.sync(DMA_BUF_SYNC_START);
      if (bytes)
        to_preview_bytes(pic, yv12, &packed);
      const double sharp = focus ? sharpness(pic) : 0;
      if (whole)
        client.picture(pic, ts);
      const bool copied = to && copy && copy_frame(pic, &frame);
      m.sync(DMA_BUF_SYNC_END);
      if (focus)
        client.focus->frame(sharp);
      if (bytes)
        client.bytes(packed);
      if (copy) {
        if (copied)
          show(to, std::move(frame), ts);
        return;
      }
    }
    if (!to)
      return;
    const auto& ps = fb.planes();
    frame.fd = ps[0].fd.get();
    frame.plane_count = 2;
    for (int i = 0; i < 2; ++i) {
      const auto& p = ps[static_cast<std::size_t>(i)];
      frame.planes[i] = {p.offset, stride, p.fd.get()};
    }
    frame.drm_format = libcamera::formats::NV12.fourcc();
    show(to, std::move(frame), ts);
  }

  void show(const Feed& to, gfx::DmabufFrame frame, std::int64_t ts) const {
    frame.width = width;
    frame.height = height;
    frame.modifier = 0;  // linear
    frame.yuv_matrix = matrix;
    frame.yuv_full_range = full_range;
    to(frame, ts);
  }

  // The picture in a buffer of the GPU's making. `frame` then holds that one
  // and no longer the camera's.
  bool copy_frame(const Picture& pic, gfx::DmabufFrame* frame) {
#if ACL_HAVE_GL
    std::string err;
    if (!pool && !pool_failed) {
      pool = gfx::SwFramePool::create(width, height, &err);
      if (!pool) {
        pool_failed = true;
        log::w(kTag, "preview: no buffers to show it in ({})", err);
      }
    }
    if (!pool)
      return false;
    const std::uint16_t t = frame->turn;
    const bool m = frame->mirror;
    gfx::DmabufFrame out{};
    if (!pool->write(
            [&pic](const gfx::SwFramePool::Mapped& to) {
              to_nv12(pic, to.y, to.y_stride, to.uv, to.uv_stride);
            },
            &out, &err)) {
      log::w(kTag, "preview: a frame was dropped ({})", err);
      return false;
    }
    *frame = std::move(out);
    frame->turn = t;
    frame->mirror = m;
    return true;
#else
    (void)pic, (void)frame;
    return false;
#endif
  }
};

Preview::Preview(std::shared_ptr<Impl> d) : d_(std::move(d)) {}

std::unique_ptr<Preview> Preview::start(
    std::shared_ptr<libcamera::Camera> camera,
    const PreviewConfig& want,
    PreviewClient client) {
  namespace lc = libcamera;
  auto config = camera->generateConfiguration(
      {want.still ? lc::StreamRole::StillCapture : lc::StreamRole::Viewfinder});
  if (!config || config->empty())
    return nullptr;
  lc::StreamConfiguration& sc = config->at(0);
  const auto formats = sc.formats().pixelformats();
  const bool nv12 = std::find(formats.begin(), formats.end(),
                              lc::formats::NV12) != formats.end();
  sc.pixelFormat = nv12 ? lc::formats::NV12 : lc::formats::YUYV;
  sc.size = lc::Size(want.width, want.height);
  sc.bufferCount = kBuffers;
  const lc::PixelFormat format = sc.pixelFormat;
  // The camera may adjust what it is asked for; the size and the format are
  // the app's and a4l's, and must stand.
  if (config->validate() == lc::CameraConfiguration::Invalid ||
      sc.size != lc::Size(want.width, want.height) ||
      sc.pixelFormat != format) {
    log::w(kTag, "preview: the camera does not take {}x{} (it offers {})",
           want.width, want.height, sc.toString());
    return nullptr;
  }
  if (const int rc = camera->configure(config.get()); rc != 0) {
    log::w(kTag, "preview: configure failed ({})", rc);
    return nullptr;
  }

  auto d = std::make_shared<Impl>();
  d->camera = camera;
  d->client = std::move(client);
  d->stream = sc.stream();
  d->width = want.width;
  d->height = want.height;
  d->stride = sc.stride;
  d->yuyv = !nv12;
  d->yv12 = want.yv12;
  d->still = want.still;
  // ACL_CAMERA_COPY: copy every frame, to try that path on a camera whose
  // buffers the GPU takes.
  d->copy = d->yuyv || d->stride % kImportStride != 0 ||
            std::getenv("ACL_CAMERA_COPY") != nullptr;
  if (sc.colorSpace) {
    switch (sc.colorSpace->ycbcrEncoding) {
      case lc::ColorSpace::YcbcrEncoding::Rec601:
        d->matrix = 6;
        break;
      case lc::ColorSpace::YcbcrEncoding::Rec709:
        d->matrix = 1;
        break;
      case lc::ColorSpace::YcbcrEncoding::Rec2020:
        d->matrix = 9;
        break;
      case lc::ColorSpace::YcbcrEncoding::None:
        break;
    }
    d->full_range = sc.colorSpace->range == lc::ColorSpace::Range::Full;
  }

  d->allocator = std::make_unique<lc::FrameBufferAllocator>(camera);
  if (const int n = d->allocator->allocate(d->stream); n <= 0) {
    log::w(kTag, "preview: no capture buffers ({})", n);
    return nullptr;
  }
  for (const auto& fb : d->allocator->buffers(d->stream)) {
    if (fb->planes().size() < (nv12 ? 2U : 1U)) {
      log::w(kTag, "preview: a capture buffer has too few planes");
      return nullptr;
    }
    std::unique_ptr<lc::Request> r = camera->createRequest();
    if (!r || r->addBuffer(d->stream, fb.get()) != 0)
      return nullptr;
    d->requests.push_back(std::move(r));
  }

  lc::ControlList controls(camera->controls());
  if (auto it = camera->controls().find(&lc::controls::FrameDurationLimits);
      it != camera->controls().end()) {
    // Without limits some cameras expose for as long as the sensor can, a
    // second or more in a dark room.
    const auto lo = it->second.min().get<std::int64_t>();
    const auto hi = std::max(lo, it->second.max().get<std::int64_t>());
    const auto us = [&](double fps) {
      return std::clamp(static_cast<std::int64_t>(1e6 / std::max(fps, 0.1)), lo,
                        hi);
    };
    const std::array<std::int64_t, 2> limits{us(want.max_fps),
                                             us(want.min_fps)};
    controls.set(lc::controls::FrameDurationLimits, limits);
    // And with the first request: some pipelines, rkisp1's among them, do not
    // read what start() is given, and then expose for as long as they like.
    d->requests.front()->controls().set(lc::controls::FrameDurationLimits,
                                        limits);
  }

  camera->requestCompleted.connect(d.get(), &Impl::completed);
  d->running = true;
  std::unique_ptr<Preview> p(new Preview(d));
  if (const int rc = camera->start(&controls); rc != 0) {
    log::w(kTag, "preview: the camera did not start ({})", rc);
    return nullptr;  // ~Preview undoes the rest
  }
  d->worker = std::thread([raw = d.get()] { raw->run(); });
  {
    std::lock_guard<std::mutex> lk(d->mu);
    for (const auto& r : d->requests)
      if (const int rc = camera->queueRequest(r.get()); rc != 0)
        log::w(kTag, "preview: a buffer was not queued ({})", rc);
  }
  log::i(kTag, "preview: {}, {} buffers, {}", sc.toString(), d->requests.size(),
         d->copy ? "copied" : "shown as captured");
  return p;
}

Preview::~Preview() {
  d_->closing = true;
  {
    std::lock_guard<std::mutex> lk(d_->mu);
    d_->running = false;
  }
  d_->cv.notify_all();
  if (d_->worker.joinable())
    d_->worker.join();
  d_->camera->stop();
  d_->camera->requestCompleted.disconnect(d_.get());
}

void Preview::show_on(Feed feed) {
  std::lock_guard<std::mutex> lk(d_->mu);
  d_->feed.swap(feed);
}

void Preview::set_turn(int degrees, bool mirror) {
  std::lock_guard<std::mutex> lk(d_->mu);
  d_->turn = static_cast<std::uint16_t>(((degrees % 360) + 360) % 360);
  d_->mirror = mirror;
}

}  // namespace acl::svc::camera

#else  // !ACL_HAVE_LIBCAMERA

namespace acl::svc::camera {
struct Preview::Impl {};
Preview::Preview(std::shared_ptr<Impl> d) : d_(std::move(d)) {}
std::unique_ptr<Preview> Preview::start(std::shared_ptr<libcamera::Camera>,
                                        const PreviewConfig&,
                                        PreviewClient) {
  return nullptr;
}
Preview::~Preview() = default;
void Preview::show_on(Feed) {}
void Preview::set_turn(int, bool) {}
}  // namespace acl::svc::camera

#endif
