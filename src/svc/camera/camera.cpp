// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l; libcamera's public C++ API (CameraManager,
// Camera::properties, properties::Location, Rotation, Model). No GPL-3.0
// sources.

#include "svc/camera/camera.h"

#include <memory>
#include <mutex>

#include "acl_config.h"
#include "log/log.h"

#if ACL_HAVE_LIBCAMERA
#include <libcamera/camera.h>
#include <libcamera/camera_manager.h>
#include <libcamera/property_ids.h>
#endif

namespace acl::svc::camera {
namespace {

constexpr const char* kTag = "acl.svc.camera";

struct List {
  std::vector<CameraDesc> cameras;
  std::string source;
};

List find() {
  List out;
#if ACL_HAVE_LIBCAMERA
  // One CameraManager per process, kept for the cameras' use later; it is
  // started here, the first time an app asks, and not before.
  static std::unique_ptr<libcamera::CameraManager> manager;
  manager = std::make_unique<libcamera::CameraManager>();
  if (const int rc = manager->start(); rc != 0) {
    out.source = "libcamera did not start (" + std::to_string(rc) + ")";
    manager.reset();
    return out;
  }
  out.source = "libcamera " + manager->version();
  for (const auto& cam : manager->cameras()) {
    CameraDesc d;
    d.id = cam->id();
    const libcamera::ControlList& p = cam->properties();
    if (const auto model = p.get(libcamera::properties::Model))
      d.model = *model;
    if (const auto loc = p.get(libcamera::properties::Location)) {
      d.facing = *loc == libcamera::properties::CameraLocationBack
                     ? kFacingBack
                     : kFacingFront;
      d.external = *loc == libcamera::properties::CameraLocationExternal;
    } else {
      d.external = true;
    }
    if (const auto rot = p.get(libcamera::properties::Rotation))
      d.orientation = ((*rot % 360) + 360) % 360;
    out.cameras.push_back(std::move(d));
  }
#else
  out.source = "built without libcamera";
#endif
  return out;
}

const List& list() {
  static std::once_flag once;
  static List l;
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

}  // namespace acl::svc::camera
