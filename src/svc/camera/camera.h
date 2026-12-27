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

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "svc/camera/preview.h"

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
  // How far the image is to be turned clockwise to be upright, in degrees:
  // CameraInfo.orientation, from properties::Rotation.
  int orientation = 0;
};

// The cameras, found on the first call. Empty without libcamera, or where it
// finds none.
const std::vector<CameraDesc>& cameras();

// Where they came from, for the log: "libcamera <version>", or why none.
const std::string& source();

// A camera an app has opened (Camera.open), held for it until it lets go.
// What it can do comes from libcamera, as android.hardware.Camera.Parameters
// names it: the frame sizes of the formats a4l turns into NV21 for a preview
// (YUYV, NV12) and the frame rates the camera allows. Its calls come from the
// app's thread, one at a time.
class Session {
 public:
  // Camera `index` of cameras(). nullptr and *error -ENODEV for no such
  // camera, -EBUSY for one another process holds; *error 0 otherwise.
  static std::unique_ptr<Session> open(int index, int* error);
  ~Session();
  Session(const Session&) = delete;
  Session& operator=(const Session&) = delete;

  // Camera.Parameters, flattened ("key=value;key=value").
  std::string parameters() const;
  // Takes the app's, as Camera.setParameters gives them. False, and nothing
  // changed, for a preview size or format the camera does not have.
  bool set_parameters(const std::string& flat);

  // Camera.startPreview, with the size, layout and frame rates of the
  // parameters. True if it runs already; false when the camera does not
  // start.
  bool start_preview(PreviewClient client);
  void stop_preview();
  // Camera.takePicture: stops the preview, as Android's does, and has
  // `client`.still given one picture of picture-size. False when the camera
  // does not start.
  bool take_picture(PreviewClient client);
  bool previewing() const;
  // Camera.autoFocus and cancelAutoFocus, on a preview: see Focuser. A camera
  // whose focus is fixed is always in focus.
  void on_focus(std::function<void(bool)> done,
                std::function<void(bool)> moving);
  std::optional<bool> autofocus();
  void cancel_autofocus();
  // Where the preview is shown and how (Camera.setDisplayOrientation; a front
  // camera's is mirrored). Kept for the previews started later.
  void show_on(Feed feed);
  void set_display_orientation(int degrees);

 private:
  Session();
  struct Impl;
  std::unique_ptr<Impl> d_;
};

// What camera `index` of cameras() can do, as Session::parameters() has it
// when just opened, without opening it. Empty for no such camera.
std::string describe(int index);

// "key=value;..." to a map and back, as Camera.Parameters flattens them.
std::map<std::string, std::string> unflatten(const std::string& flat);
std::string flatten(const std::map<std::string, std::string>& params);

// The preview the parameters ask for: preview-size, preview-format, and
// preview-fps-range, whose upper end preview-frame-rate may lower.
PreviewConfig preview_config(const std::map<std::string, std::string>& params);
// The same for a photo: picture-size, and preview-fps-range's frame rates.
PreviewConfig photo_config(const std::map<std::string, std::string>& params);

}  // namespace acl::svc::camera

#endif  // ACL_SVC_CAMERA_CAMERA_H
