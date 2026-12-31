// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l; libcamera's public C++ API (Camera, Request,
// FrameBufferAllocator, ColorSpace, controls::FrameDurationLimits); dma-buf
// uapi (linux/dma-buf.h, DMA_BUF_IOCTL_SYNC). No GPL-3.0 sources.

#include "svc/camera/preview.h"

#include "acl_config.h"

#include <fcntl.h>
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
#include <optional>
#include <string>
#include <thread>
#include <utility>

#include "log/log.h"
#include "svc/camera/picture.h"
#include "svc/camera/source.h"
#if ACL_HAVE_GL
#include "gfx/sw_frame_pool.h"
#endif

namespace acl::svc::camera {
namespace {

constexpr const char* kTag = "acl.svc.camera";

// DRM_FORMAT_NV12, without libdrm for one number.
constexpr std::uint32_t kNv12 = 'N' | 'V' << 8 | '1' << 16 | '2' << 24;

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
  bool open(const std::vector<acl_camera_plane>& ps,
            std::array<const std::uint8_t*, 2>* planes) {
    std::map<int, std::size_t> ends;
    for (const auto& p : ps) {
      std::size_t& end = ends[p.fd];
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
      (*planes)[i] = static_cast<const std::uint8_t*>(maps_[ps[i].fd].first) +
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

// One buffer of the camera's: its planes, at descriptors of a4l's own, so that
// a frame that is still shown keeps the memory and not the camera.
struct Buffer {
  std::vector<acl_camera_plane> planes;
  Buffer() = default;
  ~Buffer() {
    for (const int fd : own_)
      ::close(fd);
  }
  Buffer(const Buffer&) = delete;
  Buffer& operator=(const Buffer&) = delete;
  // `own`: the descriptor is this one's to close, and not a plane's before it.
  void add(const acl_camera_plane& p, bool own) {
    if (own)
      own_.push_back(p.fd);
    planes.push_back(p);
  }
  int shared_fd(unsigned plane) const { return planes[plane].fd; }

 private:
  std::vector<int> own_;
};

}  // namespace

// The Preview's. A frame held somewhere keeps its buffer's memory and not this,
// which has the camera, and with it libcamera's manager and all its devices: a
// view keeps the last frame it was given for as long as it is there.
struct Preview::Impl : std::enable_shared_from_this<Preview::Impl> {
  const acl_camera_module* m = nullptr;
  std::shared_ptr<acl_camera> camera;
  acl_camera_stream* stream = nullptr;
  std::vector<std::shared_ptr<Buffer>> buffers;
  std::map<unsigned, Mapping> mappings;  // the worker's, by buffer

  ~Impl() {
    if (stream != nullptr)
      m->release(stream);
  }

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
  bool running = false;                  // guarded by mu
  std::optional<acl_camera_frame> next;  // the newest frame; guarded by mu
  Feed feed;                             // guarded by mu
  std::uint16_t turn = 0;                // guarded by mu
  bool mirror = false;                   // guarded by mu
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
  void completed(const acl_camera_frame& f) {
    std::lock_guard<std::mutex> lk(mu);
    if (!running)
      return;
    if (f.ok == 0) {
      queue_again(f.buffer);
      return;
    }
    if (next)
      queue_again(next->buffer);
    next = f;
    cv.notify_one();
  }

  // Under mu.
  void queue_again(unsigned buffer) {
    if (const int rc = m->queue(stream, buffer); rc != 0)
      log::w(kTag, "preview: a buffer was not queued ({})", rc);
  }

  // The last holder of a frame has let it go. Any thread.
  void give_back(unsigned buffer) {
    std::lock_guard<std::mutex> lk(mu);
    if (running)
      queue_again(buffer);
  }

  void run() {
    if (client.thread_begin)
      client.thread_begin();
    for (;;) {
      acl_camera_frame r{};
      Feed to;
      gfx::DmabufFrame frame{};
      {
        std::unique_lock<std::mutex> lk(mu);
        const auto ready = [this] { return !running || next.has_value(); };
        if (!still)
          cv.wait(lk, ready);
        else if (!cv.wait_for(lk, kStillWait, ready))
          running = false;  // the camera gives nothing
        if (!running)
          break;
        r = *std::exchange(next, std::nullopt);
        to = feed;
        frame.turn = turn;
        frame.mirror = mirror;
      }
      if (still) {
        if (!settled(r)) {
          give_back(r.buffer);
          continue;
        }
        {
          std::lock_guard<std::mutex> lk(mu);
          running = false;
        }
        // Read before the camera stops: `r` is its last frame.
        picture_taken = take(r.buffer);
        break;
      }
      deliver(r, to, std::move(frame));
    }
    if (still && !closing) {
      m->stop(stream);  // ~Preview does it again, to no effect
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
  bool settled(const acl_camera_frame& r) {
    const auto now = std::chrono::steady_clock::now();
    if (frames++ == 0)
      first_frame = now;
    if (now - first_frame >= kSettle)
      return true;
    // The first frames may carry the state of before.
    return frames > 4 && r.settled != 0;
  }

  // Copies the photo out of a buffer. A camera's memory may not be cached, and
  // is then read many times faster whole than a byte at a time.
  bool take(unsigned buffer) {
    std::array<const std::uint8_t*, 2> at{};
    Mapping& map = mappings[buffer];
    if (!map.open(buffers[buffer]->planes, &at)) {
      log::w(kTag, "photo: the camera's buffers cannot be read");
      return false;
    }
    const std::size_t luma = std::size_t{stride} * height;
    const std::size_t chroma =
        yuyv ? 0 : std::size_t{stride} * ((height + 1) / 2);
    packed.resize(luma + chroma);
    map.sync(DMA_BUF_SYNC_START);
    std::memcpy(packed.data(), at[0], luma);
    if (chroma != 0)
      std::memcpy(packed.data() + luma, at[1], chroma);
    map.sync(DMA_BUF_SYNC_END);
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

  void deliver(const acl_camera_frame& r,
               const Feed& to,
               gfx::DmabufFrame frame) {
    const std::shared_ptr<Buffer>& buffer = buffers[r.buffer];
    // The buffer is the camera's again once this and every copy is gone, if the
    // preview still runs then. Its memory is there until then, by its fds.
    frame.hold = std::shared_ptr<void>(
        buffer.get(),
        [preview = weak_from_this(), buffer, n = r.buffer](void*) {
          if (const auto self = preview.lock())
            self->give_back(n);
        });
    const std::int64_t ts = r.timestamp;
    const bool bytes = client.wants_bytes && client.wants_bytes();
    const bool focus = client.focus && client.focus->wants_frame();
    const bool whole = client.frame && client.frame(ts) && client.picture;
    if (bytes || focus || whole || (to && copy)) {
      Mapping& map = mappings[r.buffer];
      std::array<const std::uint8_t*, 2> at{};
      if (!map.open(buffer->planes, &at)) {
        if (!std::exchange(said_unmapped, true))
          log::w(kTag, "preview: the camera's buffers cannot be read");
        return;
      }
      const Picture pic = picture(at);
      map.sync(DMA_BUF_SYNC_START);
      if (bytes)
        to_preview_bytes(pic, yv12, &packed);
      const double sharp = focus ? sharpness(pic) : 0;
      if (whole)
        client.picture(pic, ts);
      const bool copied = to && copy && copy_frame(pic, &frame);
      map.sync(DMA_BUF_SYNC_END);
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
    const auto& ps = buffer->planes;
    frame.fd = ps[0].fd;
    frame.plane_count = 2;
    for (int i = 0; i < 2; ++i) {
      const auto& p = ps[static_cast<std::size_t>(i)];
      frame.planes[i] = {p.offset, stride, p.fd};
    }
    frame.drm_format = kNv12;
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

std::unique_ptr<Preview> Preview::start(std::shared_ptr<acl_camera> camera,
                                        const PreviewConfig& want,
                                        PreviewClient client) {
  const acl_camera_module* const m = module(nullptr);
  if (m == nullptr || !camera)
    return nullptr;
  auto d = std::make_shared<Impl>();
  d->m = m;
  d->camera = std::move(camera);
  const acl_camera_want ask{want.width,         want.height,  kBuffers,
                            want.still ? 1 : 0, want.min_fps, want.max_fps};
  acl_camera_layout got{};
  std::array<char, 256> why{};
  d->stream = m->configure(d->camera.get(), &ask, &got, why.data(), why.size());
  if (d->stream == nullptr) {
    log::w(kTag, "preview: the camera was not set up: {}", why.data());
    return nullptr;
  }
  d->client = std::move(client);
  d->width = want.width;
  d->height = want.height;
  d->stride = got.stride;
  d->yuyv = got.fourcc != kNv12;
  d->yv12 = want.yv12;
  d->still = want.still;
  d->matrix = static_cast<std::uint8_t>(got.matrix);
  d->full_range = got.full_range != 0;
  // ACL_CAMERA_COPY: copy every frame, to try that path on a camera whose
  // buffers the GPU takes.
  d->copy = d->yuyv || d->stride % kImportStride != 0 ||
            std::getenv("ACL_CAMERA_COPY") != nullptr;
  for (unsigned i = 0; i < got.buffers; ++i) {
    std::array<acl_camera_plane, 4> ps{};
    const unsigned n = std::min<unsigned>(
        m->planes(d->stream, i, ps.data(), ps.size()), ps.size());
    auto b = std::make_shared<Buffer>();
    for (unsigned k = 0; k < n; ++k) {
      // One descriptor for the planes that share one, as they are mapped once.
      int fd = -1;
      for (unsigned j = 0; j < k && fd < 0; ++j)
        if (ps[j].fd == ps[k].fd)
          fd = b->shared_fd(j);
      const bool own = fd < 0;
      if (own)
        fd = ::fcntl(ps[k].fd, F_DUPFD_CLOEXEC, 0);
      if (fd < 0) {
        log::w(kTag, "preview: no descriptor for a capture buffer");
        return nullptr;
      }
      b->add({fd, ps[k].offset, ps[k].length}, own);
    }
    d->buffers.push_back(std::move(b));
  }

  d->running = true;
  std::unique_ptr<Preview> p(new Preview(d));
  if (const int rc = m->start(d->stream, d.get(),
                              [](void* to, const acl_camera_frame* f) {
                                static_cast<Impl*>(to)->completed(*f);
                              });
      rc != 0) {
    log::w(kTag, "preview: the camera did not start ({})", rc);
    return nullptr;  // ~Preview undoes the rest
  }
  d->worker = std::thread([raw = d.get()] { raw->run(); });
  {
    std::lock_guard<std::mutex> lk(d->mu);
    for (unsigned i = 0; i < got.buffers; ++i)
      d->queue_again(i);
  }
  log::i(kTag, "preview: {}, {} buffers, {}", got.text, got.buffers,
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
  d_->m->stop(d_->stream);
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
