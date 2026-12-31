// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design (issue #571). No GPL-3.0 sources.
#include "runtime/remote_surface.h"

#if ACL_HAVE_GL

#include <fcntl.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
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
// Times one Surface can be passed on.
constexpr int kMaxForwards = 16;
// Frames a producer may have with the owner. A gbm window has four buffers.
constexpr int kMaxWithOwner = 8;
// SurfaceReady.ok: what the Surface takes.
constexpr std::uint32_t kTakesFrames = 1;
constexpr std::uint32_t kTakesVideo = 2;

// One producer. Shared by its thread and by the frames that are in use.
struct Export {
  std::uint64_t id = 0;
  ipc::Channel channel;
  std::mutex send_mu;
  std::atomic<int> with_owner{0};
  std::atomic<bool> ended{false};
  VideoSink video;  // a SurfaceTexture's; empty for the plane's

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
  bool drawn = false;  // plane_surface_show put a frame there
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
  if (e.video) {
    m.type = ipc::MsgType::VideoReleased;
    m.u32 = buffer;
  } else {
    m.type = ipc::MsgType::FrameReleased;
    m.released.buffer_id = buffer;
  }
  e.with_owner.fetch_sub(1);
  e.send(m);
}

// Closes what came with a message.
struct Fds {
  ipc::Received& r;
  ~Fds() {
    if (r.fd0 >= 0)
      ::close(r.fd0);
    if (r.fd1 >= 0)
      ::close(r.fd1);
  }
};

// A decoded frame from `e`. False ends it. Owns the received descriptors.
bool take_video(const std::shared_ptr<Export>& e, ipc::Received& r) {
  const Fds fds{r};
  std::int64_t timestamp_ns = 0;
  if (r.msg.type != ipc::MsgType::VideoFrame ||
      r.extra.size() != sizeof(timestamp_ns)) {
    log::w(kTag, "a decoder sent something that is no frame; it is cut off");
    return false;
  }
  std::memcpy(&timestamp_ns, r.extra.data(), sizeof(timestamp_ns));
  const ipc::VideoFrame& v = r.msg.video;
  if (e->with_owner.fetch_add(1) >= kMaxWithOwner) {
    log::w(kTag, "a decoder sends without waiting; it is cut off");
    return false;
  }
  wm::BufferFacts facts[ipc::kMaxVideoBuffers];
  std::size_t buffers = 0;
  for (const int fd : {r.fd0, r.fd1})
    if (fd >= 0)
      facts[buffers++] = wm::inspect_buffer(fd);
  // Which layouts can be sampled is the driver's to say, at the import.
  wm::VideoLimits limits;
  limits.have_surface = true;
  limits.modifiers = std::span(&v.modifier, 1);
  const wm::FrameVerdict verdict =
      wm::check_video_frame(v, std::span(facts, buffers), limits);
  if (verdict != wm::FrameVerdict::Ok) {
    log::w(kTag, "a decoder's frame is refused ({}); it is cut off",
           wm::verdict_name(verdict));
    return false;
  }
  gfx::DmabufFrame f;
  f.fd = r.fd0;
  f.width = v.w;
  f.height = v.h;
  f.crop_x = v.crop_x;
  f.crop_y = v.crop_y;
  f.plane_count = v.plane_count;
  for (std::uint32_t i = 0; i < v.plane_count; ++i) {
    f.planes[i].stride = v.stride[i];
    f.planes[i].offset = v.offset[i];
    if (v.buffer[i] == 1)
      f.planes[i].fd = r.fd1;
  }
  f.modifier = v.modifier;
  f.drm_format = v.drm_format;
  f.mem_size = facts[0].size;
  f.modifier_tiled = v.modifier != 0;
  f.yuv_matrix =
      v.yuv_matrix <= 255 ? static_cast<std::uint8_t>(v.yuv_matrix) : 2;
  f.yuv_full_range = v.yuv_full_range == 1;
  f.hold = std::shared_ptr<void>(
      nullptr, [e, id = v.id](void*) { say_released(*e, id); });
  e->video(f, timestamp_ns);
  return true;
}

// A frame from `e`. False ends it. Owns the received descriptors.
bool take_frame(const std::shared_ptr<Export>& e, ipc::Received& r) {
  const Fds fds{r};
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

void greet(Export& e);

void serve(const std::shared_ptr<Export>& e) {
  ipc::Received r;
  int greetings = 0;
  while (!e->ended.load() && e->channel.recv(r)) {
    if (r.msg.type == ipc::MsgType::SurfaceReady) {
      const Fds fds{r};
      if (++greetings > kMaxForwards)
        break;
      greet(*e);  // the producer passed it on
    } else if (!(e->video ? take_video(e, r) : take_frame(e, r))) {
      break;
    }
  }
  e->end();
  Plane& p = plane();
  std::lock_guard<std::mutex> lk(p.mu);
  std::erase(p.exports, e);
}

// The first messages of a producer's end. For the plane's, also with p.mu
// held by the caller: greet() takes it.
void greet_locked(Export& e, const Plane& p) {
  ipc::Message ready;
  ready.type = ipc::MsgType::SurfaceReady;
  ready.surface_ready.ok = e.video ? kTakesVideo : kTakesFrames;
  if (e.video) {
    e.send(ready);
    e.send(size_message(1, 1));  // a decoder's frames have their own
    return;
  }
  ready.surface_ready.modifier_count =
      static_cast<std::uint32_t>(p.modifiers.size());
  const auto extra = std::as_bytes(std::span(p.modifiers));
  ready.extra_len = static_cast<std::uint32_t>(extra.size());
  e.send(ready, extra);
  e.send(size_message(p.w, p.h));
  ipc::Message state;
  state.type = ipc::MsgType::PresentState;
  state.present_state.refresh_ns = p.refresh_ns;
  e.send(state);
}
void greet(Export& e) {
  Plane& p = plane();
  std::lock_guard<std::mutex> lk(p.mu);
  greet_locked(e, p);
}

// A new producer's end: its thread runs, and the descriptor is the caller's.
// With p.mu held. -1 on failure.
int open_export(Plane& p, VideoSink video) {
  const auto same = [&video](const auto& e) {
    return static_cast<bool>(e->video) == static_cast<bool>(video);
  };
  if (std::count_if(p.exports.begin(), p.exports.end(), same) >= kMaxExports) {
    log::w(kTag, "a {}'s Surface is with {} producers; no more",
           video ? "SurfaceTexture" : "view", kMaxExports);
    return -1;
  }
  auto [mine, theirs] = ipc::Channel::make_pair();
  if (!mine.valid())
    return -1;
  auto e = std::make_shared<Export>();
  e->id = p.next_id++;
  e->channel = std::move(mine);
  e->channel.set_send_nonblocking(true);
  e->video = std::move(video);
  greet_locked(*e, p);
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

// With p.mu held. A SurfaceTexture's producers are not the plane's.
void end_locked(Plane& p) {
  for (const auto& e : p.exports)
    if (!e->video)
      e->end();
  if (p.live && (p.writer != 0 || p.drawn))
    p.sink.hide();
  p.live = false;
  p.writer = 0;
  p.drawn = false;
  p.sink = {};
}

// ── The producer ───────────────────────────────────────────────────────────

constexpr int kBuffers = 4;  // what a gbm window rotates
// How long a Surface that was passed on waits for its owner to greet.
constexpr int kGreetingMs = 1000;
// Messages it skips until then: sizes its last holder did not read.
constexpr int kMaxUnread = 1024;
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
  bool video = false;                      // takes decoded frames, and only
  // The reader's: `wake` ends it without ending the socket.
  int wake = -1;
  std::thread reader;

  std::mutex mu;  // the rest
  std::unique_ptr<gfx::GlWindow> window;
  // The driver can hold a destroyed surface while a context is bound to it,
  // so a window outlives its surface until the next is made.
  std::unique_ptr<gfx::GlWindow> retired;
  Clock::time_point last_swap{};
  PlaneStats stats;  // ACL_FRAME_STATS
  bool told_failure = false;
  // Video: frames the owner has, by id, and who still needs the Surface.
  std::vector<std::pair<std::uint32_t, std::shared_ptr<void>>> with_owner;
  std::uint32_t next_frame = 1;
  int decoders = 0;
  bool java_released = false;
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
    case ipc::MsgType::VideoReleased: {
      std::shared_ptr<void> done;  // dropped outside the lock
      std::lock_guard<std::mutex> lk(r.mu);
      const auto it =
          std::find_if(r.with_owner.begin(), r.with_owner.end(),
                       [&m](const auto& f) { return f.first == m.msg.u32; });
      if (it != r.with_owner.end()) {
        done = std::move(it->second);
        r.with_owner.erase(it);
      }
      return true;
    }
    default:
      return false;
  }
}

// The producer's end of the socket until the owner ends it, or `wake`.
void listen(Remote* r) {
  ipc::Received in;
  for (;;) {
    pollfd fds[2] = {{r->channel.native_handle(), POLLIN, 0},
                     {r->wake, POLLIN, 0}};
    if (::poll(fds, 2, -1) < 0) {
      if (errno == EINTR)
        continue;
      break;
    }
    if (fds[1].revents != 0)
      return;  // passed on: the socket is remote_surface_forward's
    if (!r->channel.recv(in, /*nonblock=*/true)) {
      if (errno == EAGAIN || errno == EINTR)
        continue;
      break;
    }
    if (!hear(*r, in))
      break;
  }
  r->closed.store(true);
  std::vector<std::pair<std::uint32_t, std::shared_ptr<void>>> frames;
  std::lock_guard<std::mutex> lk(r->mu);  // a swap sends under it
  frames.swap(r->with_owner);
  r->channel.close();
  ::close(std::exchange(r->wake, -1));
  if (r->reader.joinable())  // not being passed on
    r->reader.detach();
}

// Nobody here needs a video Surface any more: the owner hears the end. With
// r.mu held.
void end_if_unused(Remote& r) {
  if (r.video && r.java_released && r.decoders == 0 && !r.closed.load())
    ::shutdown(r.channel.native_handle(), SHUT_RDWR);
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
  return open_export(p, {});
}

bool plane_surface_size(std::int64_t handle, int* w, int* h) {
  Plane& p = plane();
  std::lock_guard<std::mutex> lk(p.mu);
  if (!p.live || handle != p.handle || handle == 0)
    return false;
  *w = p.w;
  *h = p.h;
  return true;
}

bool plane_surface_show(std::int64_t handle, const gfx::DmabufFrame& frame) {
  Plane& p = plane();
  std::lock_guard<std::mutex> lk(p.mu);
  if (!p.live || handle != p.handle || handle == 0)
    return false;
  p.drawn = true;
  p.sink.show(frame);
  return true;
}

int texture_surface_export(VideoSink show) {
  if (!show)
    return -1;
  Plane& p = plane();
  std::lock_guard<std::mutex> lk(p.mu);
  return open_export(p, std::move(show));
}

std::int64_t remote_surface_adopt(int fd) {
  if (fd < 0)
    return 0;
  auto r = std::make_unique<Remote>();
  r->channel = ipc::Channel(fd);
  // Sent before the descriptor was, so they are here: no wait. For a Surface
  // that was passed on they are on their way, behind what its last holder did
  // not read.
  ipc::Received m;
  const auto until = Clock::now() + std::chrono::milliseconds(kGreetingMs);
  const auto next = [&] {
    while (!r->channel.recv(m, /*nonblock=*/true)) {
      const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
          until - Clock::now());
      pollfd p{r->channel.native_handle(), POLLIN, 0};
      if (errno != EAGAIN || left.count() <= 0 ||
          ::poll(&p, 1, static_cast<int>(left.count())) <= 0)
        return false;
    }
    return true;
  };
  bool ready = next();
  for (int old = 0; ready && m.msg.type != ipc::MsgType::SurfaceReady; ++old)
    ready = old < kMaxUnread && hear(*r, m) && next();
  if (!ready || m.msg.type != ipc::MsgType::SurfaceReady ||
      m.extra.size() !=
          m.msg.surface_ready.modifier_count * sizeof(std::uint64_t) ||
      m.msg.surface_ready.modifier_count > ipc::kMaxModifiers) {
    log::w(kTag, "a Surface from another process could not be used");
    return 0;
  }
  r->modifiers.resize(m.msg.surface_ready.modifier_count);
  std::memcpy(r->modifiers.data(), m.extra.data(), m.extra.size());
  r->video = m.msg.surface_ready.ok == kTakesVideo;
  while (r->w.load() == 0 && next())
    if (!hear(*r, m))
      return 0;
  if (r->w.load() == 0)
    return 0;
  r->wake = ::eventfd(0, EFD_CLOEXEC);
  if (r->wake < 0)
    return 0;
  Remote* raw = r.release();
  raw->next = g_remotes.load();
  while (!g_remotes.compare_exchange_weak(raw->next, raw)) {
  }
  std::lock_guard<std::mutex> lk(raw->mu);
  raw->reader = std::thread(listen, raw);
  return reinterpret_cast<std::int64_t>(raw);
}

int remote_surface_forward(const void* window) {
  Remote* r = remote_of(window);
  if (r == nullptr)
    return -1;
  std::thread reader;
  {
    std::lock_guard<std::mutex> lk(r->mu);
    if (r->closed.load() || r->window != nullptr || r->retired != nullptr ||
        r->decoders != 0 || !r->with_owner.empty() || !r->reader.joinable())
      return -1;
    const std::uint64_t one = 1;
    if (::write(r->wake, &one, sizeof(one)) != sizeof(one))
      return -1;
    reader = std::move(r->reader);
  }
  reader.join();
  std::lock_guard<std::mutex> lk(r->mu);
  if (r->closed.exchange(true))
    return -1;  // the owner ended it meanwhile
  ::close(std::exchange(r->wake, -1));
  ipc::Message again;
  again.type = ipc::MsgType::SurfaceReady;
  const int fd = r->channel.send(again)
                     ? ::fcntl(r->channel.native_handle(), F_DUPFD_CLOEXEC, 0)
                     : -1;
  r->channel.close();
  return fd;
}

void remote_surface_released(const void* window) {
  Remote* r = remote_of(window);
  if (r == nullptr)
    return;
  std::lock_guard<std::mutex> lk(r->mu);
  r->java_released = true;
  end_if_unused(*r);
}

std::shared_ptr<void> remote_surface_video_open(const void* window) {
  Remote* r = remote_of(window);
  if (r == nullptr || !r->video)
    return nullptr;
  std::lock_guard<std::mutex> lk(r->mu);
  if (r->closed.load())
    return nullptr;
  ++r->decoders;
  return std::shared_ptr<void>(r, [](void* p) {
    auto* remote = static_cast<Remote*>(p);
    std::lock_guard<std::mutex> l(remote->mu);
    --remote->decoders;
    end_if_unused(*remote);
  });
}

bool remote_surface_video_send(const void* window,
                               const gfx::DmabufFrame& frame,
                               std::int64_t timestamp_ns) {
  Remote* r = remote_of(window);
  ipc::Message m;
  int second = -1;
  if (r == nullptr || !r->video || !wm::video_message(frame, &m, &second))
    return false;
  m.extra_len = sizeof(timestamp_ns);
  std::lock_guard<std::mutex> lk(r->mu);
  if (r->closed.load() || r->with_owner.size() >= kMaxWithOwner - 1)
    return false;
  m.video.id = r->next_frame++;
  // Kept before the send, so that the answer cannot come first.
  r->with_owner.emplace_back(m.video.id, frame.hold);
  if (r->channel.send(m, std::as_bytes(std::span(&timestamp_ns, 1)), frame.fd,
                      second))
    return true;
  r->with_owner.pop_back();
  return false;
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
  if (r == nullptr || dev == nullptr || r->closed.load() || r->video)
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
