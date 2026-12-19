// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design (issue #571). No GPL-3.0 sources.
#include "runtime/remote_surface.h"

#if ACL_HAVE_GL

#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <utility>

#include "ipc/ipc.h"
#include "log/log.h"
#include "runtime/plane_stats.h"
#include "wm/split_validate.h"

namespace acl::runtime {
namespace {

constexpr const char* kTag = "acl.surface";
using Clock = std::chrono::steady_clock;

// ── The owner ──────────────────────────────────────────────────────────────

// Producers at once. An app's parcel can be written and never read.
constexpr int kMaxExports = 16;
// Frames a producer may have with the owner. A gbm window has four buffers.
constexpr int kMaxWithOwner = 8;

// One producer. Shared by its thread and by the frames that are in use.
struct Export {
  std::uint64_t id = 0;
  ipc::Channel channel;
  std::mutex send_mu;
  std::atomic<int> with_owner{0};
  std::atomic<bool> ended{false};

  // Never waits: a producer that does not read is cut off.
  void send(const ipc::Message& m, std::span<const std::byte> extra = {}) {
    std::lock_guard<std::mutex> lk(send_mu);
    if (!ended.load() && !channel.send(m, extra))
      end();
  }
  // Wakes both sides. The descriptor stays open until the last user is gone,
  // so its number is not another file's meanwhile.
  void end() {
    if (!ended.exchange(true))
      ::shutdown(channel.native_handle(), SHUT_RDWR);
  }
};

struct Plane {
  std::mutex mu;
  bool live = false;
  std::int64_t handle = 0;
  int w = 0, h = 0;
  std::uint32_t refresh_ns = 0;
  std::vector<std::uint64_t> modifiers;
  PlaneSink sink;
  std::vector<std::shared_ptr<Export>> exports;
  std::uint64_t next_id = 1;
  // The producer whose frames are shown: the newest that has sent one. After
  // a crash an app sends its Surface to a new process while the old one's
  // socket may still be open.
  std::uint64_t writer = 0;
};
// Not destroyed: producers' threads run until the process ends.
Plane& plane() {
  static auto* p = new Plane;
  return *p;
}

ipc::Message size_message(int w, int h) {
  ipc::Message m;
  m.type = ipc::MsgType::SurfaceResize;
  m.surface.w = static_cast<std::uint32_t>(w);
  m.surface.h = static_cast<std::uint32_t>(h);
  return m;
}

void say_released(Export& e, std::uint32_t buffer) {
  ipc::Message m;
  m.type = ipc::MsgType::FrameReleased;
  m.released.buffer_id = buffer;
  e.with_owner.fetch_sub(1);
  e.send(m);
}

// A frame from `e`. False ends it. Owns the received descriptors.
bool take_frame(const std::shared_ptr<Export>& e, ipc::Received& r) {
  struct Fds {
    ipc::Received& r;
    ~Fds() {
      if (r.fd0 >= 0)
        ::close(r.fd0);
      if (r.fd1 >= 0)
        ::close(r.fd1);
    }
  } fds{r};
  if (r.msg.type != ipc::MsgType::PresentFrame || r.fd1 >= 0) {
    log::w(kTag, "a producer sent something that is no frame; it is cut off");
    return false;
  }
  const ipc::PresentFrame& f = r.msg.present;
  if (e->with_owner.fetch_add(1) >= kMaxWithOwner) {
    log::w(kTag, "a producer sends without waiting; it is cut off");
    return false;
  }
  const wm::BufferFacts facts = wm::inspect_buffer(r.fd0);
  const std::uint32_t id = f.buffer_id;
  auto hold =
      std::shared_ptr<void>(nullptr, [e, id](void*) { say_released(*e, id); });

  Plane& p = plane();
  std::lock_guard<std::mutex> lk(p.mu);
  if (!p.live || e->ended.load())
    return false;
  if (e->id < p.writer)
    return true;  // a newer producer draws: this frame goes back unseen
  wm::FrameLimits limits;
  limits.have_surface = true;
  // The producer may not have heard of a new size yet. The plane scales.
  limits.surface_w = f.w;
  limits.surface_h = f.h;
  limits.modifiers = p.modifiers;
  const wm::FrameVerdict v = wm::check_frame(f, r.fd0 >= 0, facts, limits);
  if (v != wm::FrameVerdict::Ok) {
    log::w(kTag, "a producer's frame is refused ({}); it is cut off",
           wm::verdict_name(v));
    return false;
  }
  if (p.writer != e->id) {
    p.writer = e->id;
    log::i(kTag, "another process draws into the view's Surface ({}x{})", f.w,
           f.h);
  }
  gfx::DmabufFrame frame;
  frame.fd = r.fd0;
  frame.width = f.w;
  frame.height = f.h;
  frame.drm_format = f.drm_format;
  frame.modifier = f.modifier;
  frame.plane_count = f.plane_count == 0 ? 1 : f.plane_count;
  frame.planes[0].stride = f.stride;
  frame.planes[0].offset = f.offset;
  for (std::uint32_t i = 1; i < frame.plane_count; ++i) {
    frame.planes[i].stride = f.plane_stride[i - 1];
    frame.planes[i].offset = f.plane_offset[i - 1];
  }
  frame.hold = std::move(hold);
  p.sink.show(frame);  // takes descriptors of its own, and the hold
  return true;
}

void serve(const std::shared_ptr<Export>& e) {
  ipc::Received r;
  while (!e->ended.load() && e->channel.recv(r)) {
    if (!take_frame(e, r))
      break;
  }
  e->end();
  Plane& p = plane();
  std::lock_guard<std::mutex> lk(p.mu);
  std::erase(p.exports, e);
}

// With p.mu held.
void end_locked(Plane& p) {
  for (const auto& e : p.exports)
    e->end();
  if (p.live && p.writer != 0)
    p.sink.hide();
  p.live = false;
  p.writer = 0;
  p.sink = {};
}

// ── The producer ───────────────────────────────────────────────────────────

constexpr int kBuffers = 4;  // what a gbm window rotates
constexpr std::chrono::milliseconds kWait{100};

// Never freed, so that a pointer an app kept is still known for what it was:
// a few hundred bytes for each Surface received. Its window, socket and
// thread go when the owner has ended it.
struct Remote {
  Remote* next = nullptr;
  ipc::Channel channel;
  std::vector<std::uint64_t> modifiers;
  std::atomic<int> w{0}, h{0};
  std::atomic<std::uint32_t> refresh_ns{16'666'667};
  std::atomic<bool> closed{false};
  std::atomic<std::uint32_t> released{0};  // bit i: buffer i came back

  std::mutex mu;  // the rest
  std::unique_ptr<gfx::GlWindow> window;
  // The driver can hold a destroyed surface while a context is bound to it,
  // so a window outlives its surface until the next is made.
  std::unique_ptr<gfx::GlWindow> retired;
  Clock::time_point last_swap{};
  PlaneStats stats;  // ACL_FRAME_STATS
  bool told_failure = false;
};
std::atomic<Remote*> g_remotes{nullptr};

Remote* remote_of(const void* window) {
  if (window == nullptr)
    return nullptr;
  for (Remote* r = g_remotes.load(std::memory_order_acquire); r != nullptr;
       r = r->next)
    if (r == window)
      return r;
  return nullptr;
}

bool sane(std::uint32_t w, std::uint32_t h) {
  return w > 0 && h > 0 && w <= ipc::kMaxSurfaceDim && h <= ipc::kMaxSurfaceDim;
}

// One message from the owner. False: end.
bool hear(Remote& r, ipc::Received& m) {
  if (m.fd0 >= 0)
    ::close(m.fd0);
  if (m.fd1 >= 0)
    ::close(m.fd1);
  switch (m.msg.type) {
    case ipc::MsgType::SurfaceResize:
      if (!sane(m.msg.surface.w, m.msg.surface.h))
        return false;
      r.w.store(static_cast<int>(m.msg.surface.w));
      r.h.store(static_cast<int>(m.msg.surface.h));
      return true;
    case ipc::MsgType::PresentState:
      if (m.msg.present_state.refresh_ns >= 1'000'000 &&
          m.msg.present_state.refresh_ns <= 100'000'000)
        r.refresh_ns.store(m.msg.present_state.refresh_ns);
      return true;
    case ipc::MsgType::FrameReleased:
      if (m.msg.released.buffer_id < kBuffers)
        r.released.fetch_or(1u << m.msg.released.buffer_id);
      return true;
    default:
      return false;
  }
}

// With r.mu held.
void take_back(Remote& r) {
  const std::uint32_t back = r.released.exchange(0);
  for (int i = 0; r.window != nullptr && i < kBuffers; ++i)
    if ((back & (1u << i)) != 0)
      r.window->release_buffer(i);
}

ipc::Message frame_message(const gfx::DmabufFrame& f) {
  ipc::Message m;
  m.type = ipc::MsgType::PresentFrame;
  ipc::PresentFrame& p = m.present;
  p.buffer_id = static_cast<std::uint32_t>(f.buffer_index);
  p.w = f.width;
  p.h = f.height;
  p.drm_format = f.drm_format;
  p.modifier = f.modifier;
  p.stride = f.planes[0].stride;
  p.offset = f.planes[0].offset;
  p.plane_count = f.plane_count;
  for (std::uint32_t i = 1; i < f.plane_count && i < ipc::kMaxPlanes; ++i) {
    p.plane_stride[i - 1] = f.planes[i].stride;
    p.plane_offset[i - 1] = f.planes[i].offset;
  }
  return m;
}

}  // namespace

void plane_surface_begin(std::int64_t handle,
                         int w,
                         int h,
                         std::uint32_t refresh_ns,
                         std::vector<std::uint64_t> modifiers,
                         PlaneSink sink) {
  Plane& p = plane();
  std::lock_guard<std::mutex> lk(p.mu);
  end_locked(p);
  p.live = true;
  p.handle = handle;
  p.w = w;
  p.h = h;
  p.refresh_ns = refresh_ns;
  if (modifiers.size() > ipc::kMaxModifiers)
    modifiers.resize(ipc::kMaxModifiers);
  p.modifiers = std::move(modifiers);
  p.sink = std::move(sink);
}

void plane_surface_resize(int w, int h) {
  Plane& p = plane();
  std::lock_guard<std::mutex> lk(p.mu);
  if (!p.live || (p.w == w && p.h == h) || w <= 0 || h <= 0)
    return;
  p.w = w;
  p.h = h;
  for (const auto& e : p.exports)
    e->send(size_message(w, h));
}

void plane_surface_end(std::int64_t handle) {
  Plane& p = plane();
  std::lock_guard<std::mutex> lk(p.mu);
  if (handle == 0 || handle == p.handle)
    end_locked(p);
}

int plane_surface_export(std::int64_t handle) {
  Plane& p = plane();
  std::lock_guard<std::mutex> lk(p.mu);
  if (!p.live || handle != p.handle || handle == 0)
    return -1;
  if (p.exports.size() >= kMaxExports) {
    log::w(kTag, "the view's Surface is with {} producers; no more",
           kMaxExports);
    return -1;
  }
  auto [mine, theirs] = ipc::Channel::make_pair();
  if (!mine.valid())
    return -1;
  auto e = std::make_shared<Export>();
  e->id = p.next_id++;
  e->channel = std::move(mine);
  e->channel.set_send_nonblocking(true);
  ipc::Message ready;
  ready.type = ipc::MsgType::SurfaceReady;
  ready.surface_ready.ok = 1;
  ready.surface_ready.modifier_count =
      static_cast<std::uint32_t>(p.modifiers.size());
  const auto extra = std::as_bytes(std::span(p.modifiers));
  ready.extra_len = static_cast<std::uint32_t>(extra.size());
  e->send(ready, extra);
  e->send(size_message(p.w, p.h));
  ipc::Message state;
  state.type = ipc::MsgType::PresentState;
  state.present_state.refresh_ns = p.refresh_ns;
  e->send(state);
  const int fd = ::fcntl(theirs.native_handle(), F_DUPFD_CLOEXEC, 0);
  if (fd < 0 || e->ended.load()) {
    if (fd >= 0)
      ::close(fd);
    return -1;
  }
  p.exports.push_back(e);
  std::thread(serve, e).detach();
  return fd;
}

std::int64_t remote_surface_adopt(int fd) {
  if (fd < 0)
    return 0;
  auto r = std::make_unique<Remote>();
  r->channel = ipc::Channel(fd);
  // Sent before the descriptor was, so they are here: no wait.
  ipc::Received m;
  if (!r->channel.recv(m, /*nonblock=*/true) ||
      m.msg.type != ipc::MsgType::SurfaceReady ||
      m.extra.size() !=
          m.msg.surface_ready.modifier_count * sizeof(std::uint64_t) ||
      m.msg.surface_ready.modifier_count > ipc::kMaxModifiers) {
    log::w(kTag, "a Surface from another process could not be used");
    return 0;
  }
  r->modifiers.resize(m.msg.surface_ready.modifier_count);
  std::memcpy(r->modifiers.data(), m.extra.data(), m.extra.size());
  while (r->w.load() == 0 && r->channel.recv(m, /*nonblock=*/true))
    if (!hear(*r, m))
      return 0;
  if (r->w.load() == 0)
    return 0;
  Remote* raw = r.release();
  raw->next = g_remotes.load();
  while (!g_remotes.compare_exchange_weak(raw->next, raw)) {
  }
  std::thread([raw] {
    ipc::Received in;
    while (raw->channel.recv(in))
      if (!hear(*raw, in))
        break;
    raw->closed.store(true);
    std::lock_guard<std::mutex> lk(raw->mu);  // a swap sends under it
    raw->channel.close();
  }).detach();
  return reinterpret_cast<std::int64_t>(raw);
}

bool remote_surface_is(const void* window) {
  return remote_of(window) != nullptr;
}

bool remote_surface_size(const void* window, int* w, int* h) {
  const Remote* r = remote_of(window);
  if (r == nullptr)
    return false;
  if (w != nullptr)
    *w = r->w.load();
  if (h != nullptr)
    *h = r->h.load();
  return true;
}

void* remote_surface_create_egl(const void* window,
                                gfx::GlDevice* dev,
                                void* config) {
  Remote* r = remote_of(window);
  if (r == nullptr || dev == nullptr || r->closed.load())
    return nullptr;
  // What other Surfaces' last windows still hold goes too: they may have
  // ended, with no next window to make.
  for (Remote* o = g_remotes.load(); o != nullptr; o = o->next)
    if (std::unique_lock<std::mutex> other(o->mu, std::try_to_lock);
        other.owns_lock())
      o->retired.reset();
  std::lock_guard<std::mutex> lk(r->mu);
  if (r->window != nullptr && r->window->egl_surface() != nullptr) {
    // EGL_BAD_ALLOC on Android: a window has one surface at a time.
    log::w(kTag, "a second EGLSurface for one Surface is refused");
    return nullptr;
  }
  r->window.reset();
  r->released.store(0);
  std::string err;
  auto win = dev->make_window(r->w.load(), r->h.load(), nullptr, r->modifiers,
                              &err, config);
  if (win == nullptr || !win->set_hold_buffers(true)) {
    log::w(kTag, "a {}x{} window for another process's Surface failed: {}",
           r->w.load(), r->h.load(), err);
    return nullptr;
  }
  r->window = std::move(win);
  log::i(kTag, "drawing {}x{} into another process's Surface", r->w.load(),
         r->h.load());
  return r->window->egl_surface();
}

namespace {
// The Surface whose window `egl_surface` is, locked.
std::pair<Remote*, std::unique_lock<std::mutex>> of_egl(const void* egl) {
  for (Remote* r = egl != nullptr ? g_remotes.load() : nullptr; r != nullptr;
       r = r->next) {
    std::unique_lock<std::mutex> lk(r->mu);
    if (r->window != nullptr && r->window->egl_surface() == egl)
      return {r, std::move(lk)};
  }
  return {nullptr, std::unique_lock<std::mutex>()};
}

// ACL_FRAME_STATS: one swap, with r.mu held. What the owner shows is not known
// here; a frame it has not given back yet is in the wait.
void count_swap(Remote& r, Clock::time_point begin, Clock::time_point swapped) {
  const auto ns = [](Clock::time_point t) {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            t.time_since_epoch())
            .count());
  };
  const auto s = r.stats.add(ns(begin), ns(swapped), ns(r.last_swap),
                             /*shown_total=*/-1, r.refresh_ns.load());
  if (!s)
    return;
  log::i(kTag,
         "remote-stats: {} frames at {:.1f}/s, interval p50 {:.1f}ms p99 "
         "{:.1f}ms max {:.1f}ms, {} late; app {:.1f}ms, swap {:.1f}ms, wait "
         "{:.1f}ms avg; {} swapped, {} pauses",
         PlaneStats::kFrames, s->fps, s->p50_ms, s->p99_ms, s->max_ms, s->late,
         s->app_ms, s->swap_ms, s->wait_ms, s->swaps, s->pauses);
}
}  // namespace

bool remote_surface_is_egl(const void* egl_surface) {
  return of_egl(egl_surface).first != nullptr;
}

void remote_surface_egl_destroyed(void* egl_surface) {
  auto [r, lk] = of_egl(egl_surface);
  if (r == nullptr)
    return;
  r->window->surrender_egl_surface();
  r->retired = std::move(r->window);
}

bool remote_surface_swap(void* egl_surface,
                         void (*run)(void (*fn)(void*), void* arg)) {
  static const bool frame_stats = std::getenv("ACL_FRAME_STATS") != nullptr;
  const auto begin = Clock::now();
  auto [r, lk] = of_egl(egl_surface);
  if (r == nullptr)
    return false;
  take_back(*r);
  struct Swap {
    gfx::GlWindow* win;
    gfx::DmabufFrame frame;
    std::string err;
    bool ok = false;
  } s{r->window.get(), {}, {}};
  const auto swap = +[](void* p) {
    auto* a = static_cast<Swap*>(p);
    a->ok = a->win->swap(&a->frame, &a->err);
  };
  if (run != nullptr)
    run(swap, &s);
  else
    swap(&s);
  if (!s.ok) {
    if (!std::exchange(r->told_failure, true))
      log::w(kTag, "a swap failed: {}", s.err);
  } else if (r->closed.load() ||
             !r->channel.send(frame_message(s.frame), {}, s.frame.fd)) {
    // No one to show it. The app hears of that from the owner, its own way.
    r->window->release_buffer(s.frame.buffer_index);
  }
  // The next frame needs a buffer, and the app gets no more frames than the
  // screen shows. Both bounded: the owner may be waiting for this process.
  // Not locked meanwhile: another thread may ask about its own surface.
  const gfx::GlWindow* const win = r->window.get();
  const auto now = Clock::now();
  const auto due =
      std::min(r->last_swap + std::chrono::nanoseconds(r->refresh_ns.load()),
               now + kWait);
  while ((Clock::now() < due || !r->window->has_free_buffer()) &&
         Clock::now() < now + kWait &&
         !(r->closed.load() && Clock::now() >= due)) {
    lk.unlock();
    std::this_thread::sleep_for(std::clamp<Clock::duration>(
        due - Clock::now(), std::chrono::microseconds(500),
        std::chrono::milliseconds(2)));
    lk.lock();
    if (r->window.get() != win)
      return true;
    take_back(*r);
  }
  r->last_swap = Clock::now();
  if (frame_stats && s.ok)
    count_swap(*r, begin, now);
  return true;
}

}  // namespace acl::runtime

#endif  // ACL_HAVE_GL
