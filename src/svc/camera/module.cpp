// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l; libcamera's public C++ API (CameraManager, Camera,
// Request, FrameBufferAllocator, controls, properties). No GPL-3.0 sources.
//
// The camera module: see module.h. Nothing of a4l's own is linked into it, and
// it needs only this file, that one and libcamera to be built.
#include "svc/camera/module.h"

#include <libcamera/camera.h>
#include <libcamera/camera_manager.h>
#include <libcamera/control_ids.h>
#include <libcamera/formats.h>
#include <libcamera/framebuffer_allocator.h>
#include <libcamera/property_ids.h>
#include <libcamera/request.h>
#include <libcamera/stream.h>
#include <libcamera/version.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <condition_variable>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace lc = libcamera;

struct acl_camera {
  std::shared_ptr<lc::Camera> camera;
  bool acquired = false;
};

struct acl_camera_stream {
  std::shared_ptr<lc::Camera> camera;
  lc::Stream* stream = nullptr;
  std::unique_ptr<lc::FrameBufferAllocator> allocator;
  std::vector<std::unique_ptr<lc::Request>> requests;  // by buffer
  lc::ControlList controls;
  void* to = nullptr;
  void (*frame)(void*, const acl_camera_frame*) = nullptr;
  bool connected = false;

  void completed(lc::Request* r) {
    if (r->status() == lc::Request::RequestCancelled)
      return;
    const lc::FrameMetadata& meta = r->buffers().begin()->second->metadata();
    const auto ae = r->metadata().get(lc::controls::AeState);
    acl_camera_frame f{};
    f.buffer = static_cast<std::uint32_t>(r->cookie());
    f.ok = meta.status == lc::FrameMetadata::FrameSuccess;
    f.settled = ae && *ae == lc::controls::AeStateConverged;
    f.timestamp = static_cast<std::int64_t>(meta.timestamp);
    frame(to, &f);
  }
};

namespace {

// 0.8 dropped the "Camera" from these names.
#if LIBCAMERA_VERSION_MAJOR > 0 || LIBCAMERA_VERSION_MINOR >= 8
constexpr auto kLocationBack = lc::properties::LocationBack;
constexpr auto kLocationExternal = lc::properties::LocationExternal;
#else
constexpr auto kLocationBack = lc::properties::CameraLocationBack;
constexpr auto kLocationExternal = lc::properties::CameraLocationExternal;
#endif

// The process's CameraManager, started for the first to ask and stopped when
// the last lets go. While it runs it holds the camera devices open, and some
// draw power for that alone (the lens motor of a PinePhone Pro does): an app
// that only asks which cameras there are must not keep it.
struct Shared {
  std::mutex mutex;
  std::condition_variable gone;
  std::weak_ptr<lc::CameraManager> current;
  bool alive = false;  // from its start until it is deleted
};

Shared& shared() {
  static Shared& s = *new Shared();
  return s;
}

// nullptr and *error where libcamera does not start.
std::shared_ptr<lc::CameraManager> manager(int* error) {
  Shared& s = shared();
  std::unique_lock<std::mutex> lock(s.mutex);
  *error = 0;
  // libcamera aborts on a second CameraManager: one being let go is waited for.
  for (;;) {
    if (auto m = s.current.lock())
      return m;
    if (!s.alive)
      break;
    s.gone.wait(lock);
  }
  auto m = std::make_unique<lc::CameraManager>();
  *error = m->start();
  if (*error != 0)
    return nullptr;
  s.alive = true;
  std::shared_ptr<lc::CameraManager> out(
      m.release(), [](lc::CameraManager* last) {
        last->stop();
        delete last;
        Shared& s = shared();
        const std::lock_guard<std::mutex> lock(s.mutex);
        s.alive = false;
        s.gone.notify_all();
      });
  s.current = out;
  return out;
}

// The camera with libcamera's id `id`, with its manager held for as long as the
// camera is: a camera let go after its manager posts to a thread that is gone.
std::shared_ptr<lc::Camera> camera_of(const std::string& id) {
  int rc = 0;
  std::shared_ptr<lc::CameraManager> m = manager(&rc);
  if (!m)
    return nullptr;
  std::shared_ptr<lc::Camera> cam = m->get(id);
  if (!cam)
    return nullptr;
  lc::Camera* const raw = cam.get();
  return {raw, [m = std::move(m),
                cam = std::move(cam)](lc::Camera* /*gone*/) mutable {
            cam.reset();
            m.reset();
          }};
}

// No C++ exception leaves the module.
template <typename F>
auto guarded(F&& f, decltype(f()) failed) noexcept -> decltype(f()) {
  try {
    return f();
  } catch (...) {
    return failed;
  }
}

const char* version() {
  static const std::string& v = *new std::string(lc::CameraManager::version());
  return v.c_str();
}

int list(void* to, void (*each)(void*, const acl_camera_desc*)) {
  return guarded(
      [&] {
        int rc = 0;
        const std::shared_ptr<lc::CameraManager> m = manager(&rc);
        if (!m)
          return rc;
        for (const auto& cam : m->cameras()) {
          const lc::ControlList& p = cam->properties();
          const std::string model{p.get(lc::properties::Model).value_or("")};
          acl_camera_desc d{};
          d.id = cam->id().c_str();
          d.model = model.c_str();
          if (const auto at = p.get(lc::properties::Location))
            d.location = *at == kLocationBack       ? ACL_CAMERA_BACK
                         : *at == kLocationExternal ? ACL_CAMERA_EXTERNAL
                                                    : ACL_CAMERA_FRONT;
          d.rotation = p.get(lc::properties::Rotation).value_or(0);
          each(to, &d);
        }
        return 0;
      },
      -ENOMEM);
}

acl_camera* open_camera(const char* id, int acquire, int* error) {
  *error = -ENODEV;
  return guarded(
      [&]() -> acl_camera* {
        auto c = std::make_unique<acl_camera>();
        c->camera = camera_of(id);
        if (!c->camera)
          return nullptr;
        if (acquire != 0 && c->camera->acquire() != 0) {
          *error = -EBUSY;
          return nullptr;
        }
        c->acquired = acquire != 0;
        *error = 0;
        return c.release();
      },
      nullptr);
}

void close_camera(acl_camera* c) {
  if (c != nullptr && c->acquired)
    c->camera->release();
  delete c;
}

void sizes(acl_camera* c,
           int still,
           void* to,
           void (*each)(void*, std::uint32_t, std::uint32_t)) {
  guarded(
      [&] {
        const auto config = c->camera->generateConfiguration(
            {still != 0 ? lc::StreamRole::StillCapture
                        : lc::StreamRole::Viewfinder});
        if (!config || config->empty())
          return 0;
        const lc::StreamFormats& formats = config->at(0).formats();
        for (const lc::PixelFormat& pf : formats.pixelformats())
          if (pf == lc::formats::YUYV || pf == lc::formats::NV12)
            for (const lc::Size& s : formats.sizes(pf))
              each(to, s.width, s.height);
        return 0;
      },
      0);
}

int frame_times(acl_camera* c, std::int64_t* shortest, std::int64_t* longest) {
  *shortest = *longest = 0;
  return guarded(
      [&] {
        const lc::ControlInfoMap& controls = c->camera->controls();
        const auto it = controls.find(&lc::controls::FrameDurationLimits);
        if (it == controls.end())
          return 0;
        *shortest = it->second.min().get<std::int64_t>();
        *longest = it->second.max().get<std::int64_t>();
        return 1;
      },
      0);
}

void devices(acl_camera* c, void* to, void (*each)(void*, std::int64_t)) {
  guarded(
      [&] {
        if (const auto all =
                c->camera->properties().get(lc::properties::SystemDevices))
          for (const std::int64_t d : *all)
            each(to, d);
        return 0;
      },
      0);
}

acl_camera_stream* configure(acl_camera* c,
                             const acl_camera_want* want,
                             acl_camera_layout* layout,
                             char* why,
                             std::uint32_t why_size) {
  const auto no = [&](const std::string& text) -> acl_camera_stream* {
    std::snprintf(why, why_size, "%s", text.c_str());
    return nullptr;
  };
  no("out of memory");
  return guarded(
      [&]() -> acl_camera_stream* {
        lc::Camera& cam = *c->camera;
        auto config = cam.generateConfiguration(
            {want->still != 0 ? lc::StreamRole::StillCapture
                              : lc::StreamRole::Viewfinder});
        if (!config || config->empty())
          return no("it has no such stream");
        lc::StreamConfiguration& sc = config->at(0);
        const auto formats = sc.formats().pixelformats();
        const bool nv12 = std::find(formats.begin(), formats.end(),
                                    lc::formats::NV12) != formats.end();
        const lc::PixelFormat format =
            nv12 ? lc::formats::NV12 : lc::formats::YUYV;
        const lc::Size size(want->width, want->height);
        sc.pixelFormat = format;
        sc.size = size;
        sc.bufferCount = want->buffers;
        // The camera may adjust what it is asked for; the size and the format
        // are the app's and a4l's, and must stand.
        if (config->validate() == lc::CameraConfiguration::Invalid ||
            sc.size != size || sc.pixelFormat != format)
          return no("it does not take " + size.toString() + " (it offers " +
                    sc.toString() + ")");
        if (const int rc = cam.configure(config.get()); rc != 0)
          return no("configure failed (" + std::to_string(rc) + ")");

        auto s = std::make_unique<acl_camera_stream>();
        s->camera = c->camera;
        s->stream = sc.stream();
        s->allocator = std::make_unique<lc::FrameBufferAllocator>(c->camera);
        if (const int n = s->allocator->allocate(s->stream); n <= 0)
          return no("no capture buffers (" + std::to_string(n) + ")");
        const auto& buffers = s->allocator->buffers(s->stream);
        if (buffers.size() > ACL_CAMERA_MAX_BUFFERS)
          return no("too many capture buffers");
        for (const auto& fb : buffers) {
          if (fb->planes().size() < (nv12 ? 2U : 1U))
            return no("a capture buffer has too few planes");
          std::unique_ptr<lc::Request> r =
              cam.createRequest(s->requests.size());
          if (!r || r->addBuffer(s->stream, fb.get()) != 0)
            return no("a capture buffer was not taken");
          s->requests.push_back(std::move(r));
        }

        s->controls = lc::ControlList(cam.controls());
        std::int64_t lo = 0;
        std::int64_t hi = 0;
        if (frame_times(c, &lo, &hi) != 0) {
          // Without limits some cameras expose for as long as the sensor can,
          // a second or more in a dark room.
          hi = std::max(lo, hi);
          const auto us = [&](double fps) {
            return std::clamp(
                static_cast<std::int64_t>(1e6 / std::max(fps, 0.1)), lo, hi);
          };
          const std::array<std::int64_t, 2> limits{us(want->max_fps),
                                                   us(want->min_fps)};
          s->controls.set(lc::controls::FrameDurationLimits, limits);
          // And with the first request: some pipelines, rkisp1's among them,
          // do not read what start() is given, and then expose for as long as
          // they like.
          s->requests.front()->controls().set(lc::controls::FrameDurationLimits,
                                              limits);
        }

        *layout = {};
        layout->stride = sc.stride;
        layout->buffers = static_cast<std::uint32_t>(s->requests.size());
        layout->fourcc = format.fourcc();
        layout->matrix = 2;
        if (sc.colorSpace) {
          switch (sc.colorSpace->ycbcrEncoding) {
            case lc::ColorSpace::YcbcrEncoding::Rec601:
              layout->matrix = 6;
              break;
            case lc::ColorSpace::YcbcrEncoding::Rec709:
              layout->matrix = 1;
              break;
            case lc::ColorSpace::YcbcrEncoding::Rec2020:
              layout->matrix = 9;
              break;
            case lc::ColorSpace::YcbcrEncoding::None:
              break;
          }
          layout->full_range =
              sc.colorSpace->range == lc::ColorSpace::Range::Full;
        }
        std::snprintf(layout->text, sizeof layout->text, "%s",
                      sc.toString().c_str());
        return s.release();
      },
      nullptr);
}

std::uint32_t planes(acl_camera_stream* s,
                     std::uint32_t buffer,
                     acl_camera_plane* out,
                     std::uint32_t max) {
  if (buffer >= s->requests.size())
    return 0;
  const auto& all = s->requests[buffer]->buffers().begin()->second->planes();
  for (std::uint32_t i = 0; i < max && i < all.size(); ++i)
    out[i] = {all[i].fd.get(), all[i].offset, all[i].length};
  return static_cast<std::uint32_t>(all.size());
}

int start(acl_camera_stream* s,
          void* to,
          void (*frame)(void*, const acl_camera_frame*)) {
  return guarded(
      [&] {
        s->to = to;
        s->frame = frame;
        s->camera->requestCompleted.connect(s, &acl_camera_stream::completed);
        s->connected = true;
        return s->camera->start(&s->controls);
      },
      -ENOMEM);
}

int queue(acl_camera_stream* s, std::uint32_t buffer) {
  if (buffer >= s->requests.size())
    return -EINVAL;
  return guarded(
      [&] {
        lc::Request* const r = s->requests[buffer].get();
        // A request that has been completed; a new one is left as it is, with
        // the controls it carries.
        if (r->status() != lc::Request::RequestPending)
          r->reuse(lc::Request::ReuseBuffers);
        return s->camera->queueRequest(r);
      },
      -ENOMEM);
}

void stop(acl_camera_stream* s) {
  guarded([&] { return s->camera->stop(); }, 0);
}

void release(acl_camera_stream* s) {
  if (s != nullptr && s->connected)
    s->camera->requestCompleted.disconnect(s);
  delete s;
}

constexpr acl_camera_module kModule = {
    ACL_CAMERA_MODULE_ABI,
    version,
    list,
    open_camera,
    close_camera,
    sizes,
    frame_times,
    devices,
    configure,
    planes,
    start,
    queue,
    stop,
    release,
};

}  // namespace

extern "C" __attribute__((visibility("default"))) const acl_camera_module*
acl_camera_module_v() {
  return &kModule;
}
