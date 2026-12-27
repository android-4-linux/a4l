// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l; libcamera's public C++ API (CameraManager,
// Camera::properties, properties::Location, Rotation, Model). No GPL-3.0
// sources.

#include "svc/camera/camera.h"

#include <algorithm>
#include <cerrno>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <utility>

#include "acl_config.h"
#include "log/log.h"
#include "svc/camera/focus.h"

#if ACL_HAVE_LIBCAMERA
#include <libcamera/camera.h>
#include <libcamera/camera_manager.h>
#include <libcamera/control_ids.h>
#include <libcamera/formats.h>
#include <libcamera/property_ids.h>
#include <libcamera/stream.h>
#include <libcamera/version.h>
#endif

namespace acl::svc::camera {
namespace {

constexpr const char* kTag = "acl.svc.camera";

#if ACL_HAVE_LIBCAMERA
// 0.8 dropped the "Camera" from these names.
#if LIBCAMERA_VERSION_MAJOR > 0 || LIBCAMERA_VERSION_MINOR >= 8
constexpr auto kLocationBack = libcamera::properties::LocationBack;
constexpr auto kLocationExternal = libcamera::properties::LocationExternal;
#else
constexpr auto kLocationBack = libcamera::properties::CameraLocationBack;
constexpr auto kLocationExternal =
    libcamera::properties::CameraLocationExternal;
#endif
#endif

struct List {
  std::vector<CameraDesc> cameras;
  std::string source;
};

#if ACL_HAVE_LIBCAMERA
// The process's CameraManager, started for the first to ask and stopped when
// the last lets go. While it runs it holds the camera devices open, and some
// draw power for that alone (the lens motor of a PinePhone Pro does): an app
// that only asks which cameras there are must not keep it.
struct Shared {
  std::mutex mutex;
  std::condition_variable gone;
  std::weak_ptr<libcamera::CameraManager> current;
  bool alive = false;  // from its start until it is deleted
};

Shared& shared() {
  static Shared& s = *new Shared();
  return s;
}

// nullptr and *error where libcamera does not start.
std::shared_ptr<libcamera::CameraManager> manager(int* error) {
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
  auto m = std::make_unique<libcamera::CameraManager>();
  *error = m->start();
  if (*error != 0)
    return nullptr;
  s.alive = true;
  std::shared_ptr<libcamera::CameraManager> out(
      m.release(), [](libcamera::CameraManager* last) {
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
std::shared_ptr<libcamera::Camera> camera_of(const std::string& id) {
  int rc = 0;
  std::shared_ptr<libcamera::CameraManager> m = manager(&rc);
  if (!m)
    return nullptr;
  std::shared_ptr<libcamera::Camera> cam = m->get(id);
  if (!cam)
    return nullptr;
  libcamera::Camera* const raw = cam.get();
  return {raw, [m = std::move(m),
                cam = std::move(cam)](libcamera::Camera* /*gone*/) mutable {
            cam.reset();
            m.reset();
          }};
}
#endif

List find() {
  List out;
#if ACL_HAVE_LIBCAMERA
  int rc = 0;
  const std::shared_ptr<libcamera::CameraManager> found = manager(&rc);
  if (!found) {
    out.source = "libcamera did not start (" + std::to_string(rc) + ")";
    return out;
  }
  out.source = "libcamera " + found->version();
  for (const auto& cam : found->cameras()) {
    CameraDesc d;
    d.id = cam->id();
    const libcamera::ControlList& p = cam->properties();
    if (const auto model = p.get(libcamera::properties::Model))
      d.model = *model;
    if (const auto loc = p.get(libcamera::properties::Location)) {
      d.facing = *loc == kLocationBack ? kFacingBack : kFacingFront;
      d.external = *loc == kLocationExternal;
    } else {
      d.external = true;
    }
    if (const auto rot = p.get(libcamera::properties::Rotation))
      // Counterclockwise in libcamera, clockwise in CameraInfo.
      d.orientation = ((-*rot % 360) + 360) % 360;
    out.cameras.push_back(std::move(d));
  }
#else
  out.source = "built without libcamera";
#endif
  return out;
}

const List& list() {
  static std::once_flag once;
  static List& l = *new List();
  std::call_once(once, [] {
    l = find();
    log::i(kTag, "{} camera(s) from {}", l.cameras.size(), l.source);
    for (const auto& c : l.cameras)
      log::i(kTag, "  '{}' {}{} rotated {}", c.model.empty() ? c.id : c.model,
             c.facing == kFacingBack ? "back" : "front",
             c.external ? " (external)" : "", c.orientation);
  });
  return l;
}

}  // namespace

const std::vector<CameraDesc>& cameras() {
  return list().cameras;
}

const std::string& source() {
  return list().source;
}

std::map<std::string, std::string> unflatten(const std::string& flat) {
  std::map<std::string, std::string> out;
  std::size_t at = 0;
  while (at < flat.size()) {
    std::size_t end = flat.find(';', at);
    if (end == std::string::npos)
      end = flat.size();
    const std::string item = flat.substr(at, end - at);
    if (const std::size_t eq = item.find('='); eq != std::string::npos)
      out[item.substr(0, eq)] = item.substr(eq + 1);
    at = end + 1;
  }
  return out;
}

std::string flatten(const std::map<std::string, std::string>& params) {
  std::string out;
  for (const auto& [k, v] : params) {
    if (!out.empty())
      out += ';';
    out += k + '=' + v;
  }
  return out;
}

PreviewConfig preview_config(const std::map<std::string, std::string>& params) {
  const auto value = [&params](const char* key) {
    const auto it = params.find(key);
    return it != params.end() ? it->second : std::string();
  };
  PreviewConfig c;
  unsigned w = 0;
  unsigned h = 0;
  if (std::sscanf(value("preview-size").c_str(), "%ux%u", &w, &h) == 2 &&
      w > 0 && h > 0) {
    c.width = w;
    c.height = h;
  }
  c.yv12 = value("preview-format") == "yuv420p";
  int lo = 0;
  int hi = 0;
  // In thousandths of a frame a second.
  if (std::sscanf(value("preview-fps-range").c_str(), "(%d,%d)", &lo, &hi) ==
          2 &&
      lo > 0 && hi >= lo) {
    c.min_fps = lo / 1000.0;
    c.max_fps = hi / 1000.0;
  }
  const int rate = std::atoi(value("preview-frame-rate").c_str());
  if (rate > 0 && rate < c.max_fps) {
    c.max_fps = rate;
    c.min_fps = std::min(c.min_fps, c.max_fps);
  }
  return c;
}

PreviewConfig photo_config(const std::map<std::string, std::string>& params) {
  PreviewConfig c = preview_config(params);
  c.still = true;
  const auto it = params.find("picture-size");
  unsigned w = 0;
  unsigned h = 0;
  if (it != params.end() &&
      std::sscanf(it->second.c_str(), "%ux%u", &w, &h) == 2 && w > 0 && h > 0) {
    c.width = w;
    c.height = h;
  }
  return c;
}

#if ACL_HAVE_LIBCAMERA
// What a camera opened through libcamera says it can do; nothing without it.
namespace {

std::string size_text(unsigned w, unsigned h) {
  return std::to_string(w) + "x" + std::to_string(h);
}

std::string join(const std::vector<std::string>& v) {
  std::string out;
  for (const auto& s : v) {
    if (!out.empty())
      out += ',';
    out += s;
  }
  return out;
}

// What a camera can do, as Camera.Parameters says it: sizes largest first,
// frame rates in frames per second.
struct Caps {
  std::vector<std::pair<unsigned, unsigned>> sizes;     // of a preview
  std::vector<std::pair<unsigned, unsigned>> pictures;  // of a photo
  int min_fps = 15;
  int max_fps = 30;
};

// The largest preview a4l offers: a YUYV frame past 1920x1080 comes at a few
// frames a second over USB 2, too slow to be a preview.
constexpr unsigned kMaxPreviewW = 1920;
constexpr unsigned kMaxPreviewH = 1080;
// A photo is held in memory three times over while it is encoded.
constexpr unsigned kMaxPicture = 8192;

std::map<std::string, std::string> defaults(const Caps& c) {
  std::vector<std::string> sizes;
  for (const auto& [w, h] : c.sizes)
    sizes.push_back(size_text(w, h));
  std::vector<std::string> pictures;
  for (const auto& [w, h] : c.pictures)
    pictures.push_back(size_text(w, h));
  // 640x480 if there is one, the size every app and every camera knows.
  std::string preview = sizes.empty() ? "640x480" : sizes.back();
  for (const auto& s : sizes)
    if (s == "640x480")
      preview = s;
  std::vector<std::string> rates;
  for (int r : {5, 10, 15, 20, 24, 25, 30, 60})
    if (r >= c.min_fps && r <= c.max_fps)
      rates.push_back(std::to_string(r));
  // The camera's own most is the default: an app that sets only a range is
  // not to be held to less by a rate it never asked for.
  if (rates.empty() || rates.back() != std::to_string(c.max_fps))
    rates.push_back(std::to_string(c.max_fps));
  // Half the frame rate and more, so that a dark picture may take twice the
  // time but motion is not lost, and a fixed rate.
  const auto fps_range = [](int lo, int hi) {
    return "(" + std::to_string(lo * 1000) + "," + std::to_string(hi * 1000) +
           ")";
  };
  const int slow = std::max(c.min_fps, std::max(1, c.max_fps / 2));
  const std::string range = fps_range(slow, c.max_fps);
  const std::string ranges =
      slow < c.max_fps ? range + "," + fps_range(c.max_fps, c.max_fps) : range;
  std::map<std::string, std::string> p = {
      {"preview-size", preview},
      {"preview-size-values", join(sizes)},
      {"preview-format", "yuv420sp"},
      {"preview-format-values", "yuv420sp,yuv420p"},
      {"preview-frame-rate", rates.back()},
      {"preview-frame-rate-values", join(rates)},
      {"preview-fps-range", range},
      {"preview-fps-range-values", ranges},
      {"picture-size", pictures.empty() ? preview : pictures.front()},
      {"picture-size-values", join(pictures)},
      {"picture-format", "jpeg"},
      {"picture-format-values", "jpeg"},
      {"jpeg-quality", "90"},
      {"jpeg-thumbnail-width", "160"},
      {"jpeg-thumbnail-height", "120"},
      {"jpeg-thumbnail-size-values", "0x0,160x120"},
      {"jpeg-thumbnail-quality", "90"},
      {"video-size", preview},
      {"video-size-values", join(sizes)},
      {"preferred-preview-size-for-video", preview},
      {"video-frame-format", "yuv420sp"},
      {"focus-mode", "fixed"},
      {"focus-mode-values", "fixed"},
      {"focus-distances", "Infinity,Infinity,Infinity"},
      {"max-num-focus-areas", "0"},
      {"max-num-metering-areas", "0"},
      // Not known for a camera libcamera does not describe: a webcam's
      // typical field, which an app uses for nothing but a guess at scale.
      {"focal-length", "4.0"},
      {"horizontal-view-angle", "60"},
      {"vertical-view-angle", "45"},
      {"exposure-compensation", "0"},
      {"max-exposure-compensation", "0"},
      {"min-exposure-compensation", "0"},
      {"exposure-compensation-step", "0"},
      {"auto-exposure-lock-supported", "false"},
      {"auto-whitebalance-lock-supported", "false"},
      {"whitebalance", "auto"},
      {"whitebalance-values", "auto"},
      {"antibanding", "auto"},
      {"antibanding-values", "auto"},
      {"effect", "none"},
      {"effect-values", "none"},
      {"scene-mode", "auto"},
      {"scene-mode-values", "auto"},
      {"zoom", "0"},
      {"max-zoom", "0"},
      {"zoom-ratios", "100"},
      {"zoom-supported", "false"},
      {"smooth-zoom-supported", "false"},
      {"max-num-detected-faces-hw", "0"},
      {"max-num-detected-faces-sw", "0"},
      {"recording-hint", "false"},
      {"video-snapshot-supported", "false"},
      {"video-stabilization-supported", "false"},
      {"rotation", "0"},
  };
  return p;
}

// What `cam` can do. It need not be held for this.
Caps caps_of(libcamera::Camera& cam) {
  Caps caps;
  // The sizes of the formats a4l reads, the largest first.
  const auto sizes_for = [&cam](libcamera::StreamRole role, unsigned max_w,
                                unsigned max_h) {
    std::set<std::pair<unsigned, unsigned>> seen;
    if (auto config = cam.generateConfiguration({role})) {
      const libcamera::StreamFormats& formats = config->at(0).formats();
      for (const libcamera::PixelFormat& pf : formats.pixelformats()) {
        if (pf != libcamera::formats::YUYV && pf != libcamera::formats::NV12)
          continue;
        for (const libcamera::Size& sz : formats.sizes(pf))
          if (sz.width <= max_w && sz.height <= max_h)
            seen.insert({sz.width, sz.height});
      }
    }
    std::vector<std::pair<unsigned, unsigned>> v(seen.begin(), seen.end());
    std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) {
      return a.first * a.second > b.first * b.second;
    });
    return v;
  };
  caps.sizes =
      sizes_for(libcamera::StreamRole::Viewfinder, kMaxPreviewW, kMaxPreviewH);
  caps.pictures =
      sizes_for(libcamera::StreamRole::StillCapture, kMaxPicture, kMaxPicture);
  const auto& controls = cam.controls();
  if (auto it = controls.find(&libcamera::controls::FrameDurationLimits);
      it != controls.end()) {
    const int64_t shortest = it->second.min().get<int64_t>();
    const int64_t longest = it->second.max().get<int64_t>();
    if (shortest > 0)
      caps.max_fps = static_cast<int>(1000000 / shortest);
    if (longest > 0)
      caps.min_fps = std::max(1, static_cast<int>(1000000 / longest));
    caps.min_fps = std::min(caps.min_fps, caps.max_fps);
  }
  return caps;
}

// Its focus motor; null where the focus is fixed, or libcamera's to move.
std::unique_ptr<Lens> lens_of(const libcamera::Camera& cam) {
  const auto devices =
      cam.properties().get(libcamera::properties::SystemDevices);
  return devices ? Lens::find({devices->begin(), devices->end()}) : nullptr;
}

void set_focus_modes(std::map<std::string, std::string>* params) {
  (*params)["focus-mode"] = "auto";
  (*params)["focus-mode-values"] =
      "auto,infinity,continuous-picture,continuous-video";
}

}  // namespace
#endif  // ACL_HAVE_LIBCAMERA

struct Session::Impl {
#if ACL_HAVE_LIBCAMERA
  std::shared_ptr<libcamera::Camera> camera;
#endif
  std::map<std::string, std::string> params;
  std::set<std::string> sizes;     // preview-size-values, for setParameters
  std::set<std::string> pictures;  // picture-size-values
  std::unique_ptr<Preview> photo;  // the last takePicture's
  bool mirror = false;             // a front camera's preview
  Feed feed;
  int turn = 0;
  std::unique_ptr<Preview> preview;
  std::shared_ptr<Focuser> focus;  // null where the focus is fixed

  void stop() {
    if (!preview)
      return;
    preview.reset();
    if (focus)
      focus->end();
  }
  void set_focus_mode() {
    if (!focus)
      return;
    const std::string& m = params["focus-mode"];
    focus->set_mode(m == "infinity" ? FocusMode::Infinity
                    : m == "continuous-picture" || m == "continuous-video"
                        ? FocusMode::Continuous
                        : FocusMode::Auto);
  }
};

Session::Session() : d_(std::make_unique<Impl>()) {}

Session::~Session() {
  d_->stop();
  d_->photo.reset();
#if ACL_HAVE_LIBCAMERA
  if (d_->camera)
    d_->camera->release();
#endif
}

std::unique_ptr<Session> Session::open(int index, int* error) {
  *error = -ENODEV;
  const List& l = list();
  if (index < 0 || static_cast<std::size_t>(index) >= l.cameras.size())
    return nullptr;
#if ACL_HAVE_LIBCAMERA
  std::shared_ptr<libcamera::Camera> cam =
      camera_of(l.cameras[static_cast<std::size_t>(index)].id);
  if (!cam)
    return nullptr;
  if (cam->acquire() != 0) {
    *error = -EBUSY;
    log::w(kTag, "camera {} is in use", index);
    return nullptr;
  }
  std::unique_ptr<Session> s(new Session());
  s->d_->camera = cam;
  s->d_->mirror =
      l.cameras[static_cast<std::size_t>(index)].facing == kFacingFront;
  const Caps caps = caps_of(*cam);
  s->d_->params = defaults(caps);
  if (std::shared_ptr<Lens> lens = lens_of(*cam)) {
    s->d_->focus = std::make_shared<Focuser>(
        lens->min(), lens->max(), [lens](int at) { return lens->move(at); });
    set_focus_modes(&s->d_->params);
  }
  for (const auto& [w, h] : caps.sizes)
    s->d_->sizes.insert(size_text(w, h));
  for (const auto& [w, h] : caps.pictures)
    s->d_->pictures.insert(size_text(w, h));
  log::i(kTag, "camera {} opened: {} preview size(s), {}-{} fps", index,
         caps.sizes.size(), caps.min_fps, caps.max_fps);
  *error = 0;
  return s;
#else
  return nullptr;
#endif
}

std::string describe(int index) {
#if ACL_HAVE_LIBCAMERA
  const List& l = list();
  if (index < 0 || static_cast<std::size_t>(index) >= l.cameras.size())
    return {};
  // Kept: it does not change, and finding it starts libcamera.
  static std::mutex& mutex = *new std::mutex();
  static auto& known = *new std::map<int, std::string>();
  const std::lock_guard<std::mutex> lock(mutex);
  if (const auto it = known.find(index); it != known.end())
    return it->second;
  const std::shared_ptr<libcamera::Camera> cam =
      camera_of(l.cameras[static_cast<std::size_t>(index)].id);
  if (!cam)
    return {};
  auto params = defaults(caps_of(*cam));
  if (lens_of(*cam))
    set_focus_modes(&params);
  return known[index] = flatten(params);
#else
  (void)index;
  return {};
#endif
}

std::string Session::parameters() const {
  return flatten(d_->params);
}

bool Session::start_preview(PreviewClient client) {
  if (d_->preview)
    return true;
  d_->photo.reset();
  client.focus = d_->focus;
#if ACL_HAVE_LIBCAMERA
  d_->preview =
      Preview::start(d_->camera, preview_config(d_->params), std::move(client));
#else
  (void)client;
#endif
  if (!d_->preview)
    return false;
  d_->preview->set_turn(d_->turn, d_->mirror);
  d_->preview->show_on(d_->feed);
  if (d_->focus)
    d_->focus->begin();
  return true;
}

bool Session::take_picture(PreviewClient client) {
  d_->stop();
  d_->photo.reset();
#if ACL_HAVE_LIBCAMERA
  d_->photo =
      Preview::start(d_->camera, photo_config(d_->params), std::move(client));
#else
  (void)client;
#endif
  return d_->photo != nullptr;
}

void Session::stop_preview() {
  d_->stop();
}

void Session::on_focus(std::function<void(bool)> done,
                       std::function<void(bool)> moving) {
  if (d_->focus)
    d_->focus->set_callbacks(std::move(done), std::move(moving));
}

std::optional<bool> Session::autofocus() {
  return d_->focus ? d_->focus->autofocus() : true;
}

void Session::cancel_autofocus() {
  if (d_->focus)
    d_->focus->cancel();
}

bool Session::previewing() const {
  return d_->preview != nullptr;
}

void Session::show_on(Feed feed) {
  d_->feed = std::move(feed);
  if (d_->preview)
    d_->preview->show_on(d_->feed);
}

void Session::set_display_orientation(int degrees) {
  d_->turn = degrees;
  if (d_->preview)
    d_->preview->set_turn(degrees, d_->mirror);
}

bool Session::set_parameters(const std::string& flat) {
  auto next = unflatten(flat);
  if (auto it = next.find("preview-size");
      it != next.end() && !d_->sizes.count(it->second)) {
    log::w(kTag, "setParameters: no preview size {}", it->second);
    return false;
  }
  if (auto it = next.find("picture-size");
      it != next.end() && !d_->pictures.count(it->second)) {
    log::w(kTag, "setParameters: no picture size {}", it->second);
    return false;
  }
  if (auto it = next.find("preview-format");
      it != next.end() && it->second != "yuv420sp" && it->second != "yuv420p") {
    log::w(kTag, "setParameters: no preview format {}", it->second);
    return false;
  }
  for (auto& [k, v] : next)
    d_->params[k] = v;
  d_->set_focus_mode();
  return true;
}

}  // namespace acl::svc::camera
