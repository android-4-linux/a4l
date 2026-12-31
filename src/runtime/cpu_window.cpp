// SPDX-License-Identifier: Apache-2.0
// Provenance: see cpu_window.h. No GPL-3.0 sources.

#include "runtime/cpu_window.h"

#include <cerrno>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#include "gfx/ahardware_buffer.h"
#include "gfx/dmabuf_frame.h"
#include "log/log.h"
#include "runtime/remote_surface.h"

namespace acl::runtime {
namespace {

constexpr const char* kTag = "acl.media.window";

// WINDOW_FORMAT_*
constexpr int kRgba = 1, kRgbx = 2, kRgb565 = 4;
constexpr std::uint32_t kXbgr8888 = 0x34324258;  // 'XB24': R, G, B, X in memory
// More than any screen here, and what keeps a size from overflowing.
constexpr int kMaxSide = 8192;
// The compositor holds up to two, and one is being written.
constexpr std::size_t kMaxBuffers = 4;

struct Release {
  void operator()(::AHardwareBuffer* b) const { gfx::ahb_release(b); }
};

// The dma-bufs of one size that pictures are copied to. A frame keeps its
// pool, so one may outlive the window's change of size.
struct Pool : std::enable_shared_from_this<Pool> {
  struct Buffer {
    std::unique_ptr<::AHardwareBuffer, Release> ahb;
    bool held = false;
  };
  const int w, h;
  std::mutex mu;
  std::vector<std::unique_ptr<Buffer>> buffers;

  Pool(int width, int height) : w(width), h(height) {}

  // A buffer nobody holds, held until every copy of the result is dropped.
  std::shared_ptr<Buffer> take() {
    std::lock_guard<std::mutex> lk(mu);
    Buffer* free = nullptr;
    for (const auto& b : buffers)
      if (!b->held)
        free = b.get();
    if (free == nullptr) {
      if (buffers.size() >= kMaxBuffers)
        return nullptr;
      ::AHardwareBuffer_Desc d{};
      d.width = static_cast<std::uint32_t>(w);
      d.height = static_cast<std::uint32_t>(h);
      d.layers = 1;
      d.format = 1;     // R8G8B8A8_UNORM
      d.usage = 0x130;  // CPU_WRITE_OFTEN | GPU_SAMPLED_IMAGE
      auto b = std::make_unique<Buffer>();
      b->ahb.reset(gfx::ahb_allocate(d));
      if (b->ahb == nullptr)
        return nullptr;
      free = b.get();
      buffers.push_back(std::move(b));
    }
    free->held = true;
    return {free, [self = shared_from_this()](Buffer* b) {
              std::lock_guard<std::mutex> l(self->mu);
              b->held = false;
            }};
  }
};

struct Window {
  int want_w = 0, want_h = 0, want_format = 0;  // as set; 0: not
  int w = 0, h = 0, format = 0;                 // of `pixels`
  std::vector<std::uint8_t> pixels;
  bool locked = false, told = false;
  std::shared_ptr<Pool> pool;
};

std::mutex g_mu;
// By handle. There is one plane, so one of them is of use, and one the app has
// locked is kept until it is posted: the app may be writing into it.
std::map<std::int64_t, Window> g_windows;

bool can_draw(int format) {
  return format == kRgba || format == kRgbx || format == kRgb565;
}
int pixel_size(int format) {
  return format == kRgb565 ? 2 : 4;
}

// The window of the view whose Surface holds `handle`. Under g_mu.
Window& window_of(std::int64_t handle) {
  std::erase_if(g_windows, [handle](const auto& w) {
    return w.first != handle && !w.second.locked;
  });
  return g_windows[handle];
}

void copy_row(const std::uint8_t* from, std::uint8_t* to, int w, int format) {
  if (format != kRgb565) {
    std::memcpy(to, from, static_cast<std::size_t>(w) * 4);
    return;
  }
  for (int x = 0; x < w; ++x) {
    const unsigned p = from[2 * x] | (from[2 * x + 1] << 8);
    const unsigned r = p >> 11, g = (p >> 5) & 63, b = p & 31;
    to[4 * x] = static_cast<std::uint8_t>(r << 3 | r >> 2);
    to[4 * x + 1] = static_cast<std::uint8_t>(g << 2 | g >> 4);
    to[4 * x + 2] = static_cast<std::uint8_t>(b << 3 | b >> 2);
    to[4 * x + 3] = 0xff;
  }
}

}  // namespace

int cpu_window_geometry(std::int64_t handle, int w, int h, int format) {
  if (w < 0 || h < 0 || w > kMaxSide || h > kMaxSide || (w == 0) != (h == 0))
    return -EINVAL;
  int vw = 0, vh = 0;
  if (!plane_surface_size(handle, &vw, &vh))
    return -ENODEV;
  std::lock_guard<std::mutex> lk(g_mu);
  Window& win = window_of(handle);
  win.want_w = w;
  win.want_h = h;
  if (format != 0)
    win.want_format = format;
  return 0;
}

int cpu_window_lock(std::int64_t handle, ndk::AnwBuffer* out) {
  int w = 0, h = 0;
  if (!plane_surface_size(handle, &w, &h))
    return -ENODEV;
  std::lock_guard<std::mutex> lk(g_mu);
  Window& win = window_of(handle);
  if (win.locked)
    return -EINVAL;
  if (win.want_w > 0) {
    w = win.want_w;
    h = win.want_h;
  }
  const int format = win.want_format != 0 ? win.want_format : kRgba;
  if (w <= 0 || h <= 0 || w > kMaxSide || h > kMaxSide || !can_draw(format)) {
    if (!std::exchange(win.told, true))
      log::w(kTag, "the app cannot draw a {}x{} picture of format {:#x} itself",
             w, h, static_cast<unsigned>(format));
    return -EINVAL;
  }
  if (win.w != w || win.h != h || win.format != format) {
    win.pixels.assign(static_cast<std::size_t>(w) * h * pixel_size(format), 0);
    if (win.w != w || win.h != h)
      win.pool = std::make_shared<Pool>(w, h);
    win.w = w;
    win.h = h;
    win.format = format;
    log::i(kTag, "the app draws a {}x{} picture itself, format {}", w, h,
           format);
  }
  win.locked = true;
  out->bits = win.pixels.data();
  out->width = w;
  out->height = h;
  out->stride = w;
  out->format = format;
  return 0;
}

int cpu_window_post(std::int64_t handle) {
  gfx::DmabufFrame frame;
  {
    std::lock_guard<std::mutex> lk(g_mu);
    const auto it = g_windows.find(handle);
    if (it == g_windows.end() || !it->second.locked)
      return -EINVAL;
    Window& win = it->second;
    win.locked = false;
    const std::shared_ptr<Pool::Buffer> b = win.pool->take();
    // Every buffer is on its way to the screen: this picture is not shown,
    // and the next one is.
    if (b == nullptr)
      return 0;
    std::uint32_t stride = 0;
    auto* to = static_cast<std::uint8_t*>(gfx::ahb_lock(b->ahb.get(), &stride));
    if (to == nullptr) {
      if (!std::exchange(win.told, true))
        log::w(kTag, "a picture the app drew has no buffer to go in");
      return -ENOMEM;
    }
    const std::size_t row =
        static_cast<std::size_t>(win.w) * pixel_size(win.format);
    for (int y = 0; y < win.h; ++y)
      copy_row(win.pixels.data() + y * row,
               to + y * static_cast<std::size_t>(stride), win.w, win.format);
    gfx::ahb_unlock(b->ahb.get());
    frame = b->ahb->buffer->frame();
    // A SurfaceView is opaque, whatever is written into the alpha.
    frame.drm_format = kXbgr8888;
    frame.hold = b;
  }
  return plane_surface_show(handle, frame) ? 0 : -ENODEV;
}

}  // namespace acl::runtime
