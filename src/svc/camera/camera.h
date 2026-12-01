// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l; libcamera's public C++ API (CameraManager,
// properties::Location, Rotation, Model) and the Android SDK's
// android.hardware.Camera.CameraInfo (facing, orientation). No GPL-3.0
// sources.
//
// The host's cameras as an Android app is told of them. libcamera finds them
// (a UVC webcam, a Raspberry Pi camera module); each is described once, the
// first time an app asks, and the list does not change after.
#ifndef ACL_SVC_CAMERA_CAMERA_H
#define ACL_SVC_CAMERA_CAMERA_H

#include <string>
#include <vector>

namespace acl::svc::camera {

// android.hardware.Camera.CameraInfo's facing values.
inline constexpr int kFacingBack = 0;
inline constexpr int kFacingFront = 1;

struct CameraDesc {
  std::string id;     // libcamera's id
  std::string model;  // properties::Model, or empty
  // Back for a camera on the back of the device; front for one on the front,
  // and for an external one (a webcam faces the person at the screen).
  int facing = kFacingFront;
  bool external = false;
  // How far the image is turned from upright, in degrees clockwise
  // (properties::Rotation): CameraInfo.orientation.
  int orientation = 0;
};

// The cameras, found on the first call. Empty without libcamera, or where it
// finds none.
const std::vector<CameraDesc>& cameras();

// Where they came from, for the log: "libcamera <version>", or why none.
const std::string& source();

}  // namespace acl::svc::camera

#endif  // ACL_SVC_CAMERA_CAMERA_H
