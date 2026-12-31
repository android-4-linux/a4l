// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l; libcamera's public C++ API (Camera, Request,
// FrameBufferAllocator). No GPL-3.0 sources.
//
// A camera's live picture: libcamera captures into a few buffers of its own,
// and each frame goes to the app's surface and, when asked for, to its
// PreviewCallback.
#ifndef ACL_SVC_CAMERA_PREVIEW_H
#define ACL_SVC_CAMERA_PREVIEW_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include "gfx/dmabuf_frame.h"
#include "svc/camera/focus.h"
#include "svc/camera/picture.h"

struct acl_camera;

namespace acl::svc::camera {

// Shows a frame, at its capture time in nanoseconds.
using Feed = std::function<void(const gfx::DmabufFrame&, std::int64_t)>;

// Who is given the frames. Both are called on the preview's own thread, and
// not after stop() has returned.
struct PreviewClient {
  // Whether the app wants the next frame's bytes, and the bytes. Packing them
  // costs a copy, so it is asked first.
  std::function<bool()> wants_bytes;
  std::function<void(const std::vector<std::uint8_t>&)> bytes;
  // Each frame, at its capture time, before it is shown; and the frame itself
  // when that returns true, valid during the call.
  std::function<bool(std::int64_t)> frame;
  std::function<void(const Picture&, std::int64_t)> picture;
  // For a photo (PreviewConfig::still): the one picture, valid during the
  // call, with its color matrix and range as gfx::DmabufFrame has them. A null
  // picture when the camera gave none.
  std::function<void(const Picture*, int matrix, bool full_range)> still;
  // Focuses the preview; null for a camera whose focus is fixed.
  std::shared_ptr<Focuser> focus;
  // The preview's thread is starting, and ending.
  std::function<void()> thread_begin;
  std::function<void()> thread_end;
};

struct PreviewConfig {
  unsigned width = 640, height = 480;
  bool yv12 = false;  // the bytes' layout; NV21 otherwise
  // Frames a second, the fewest and the most.
  double min_fps = 15, max_fps = 30;
  // One picture for PreviewClient::still, once the exposure has settled, and
  // the camera stops.
  bool still = false;
};

class Preview {
 public:
  // Starts `camera`, which the caller has acquired. nullptr, logged, when it
  // cannot be started so.
  static std::unique_ptr<Preview> start(std::shared_ptr<acl_camera> camera,
                                        const PreviewConfig& config,
                                        PreviewClient client);
  // Stops the camera and waits for the last frame to have been handed on. A
  // frame still on screen keeps its buffer.
  ~Preview();
  Preview(const Preview&) = delete;
  Preview& operator=(const Preview&) = delete;

  // Where the frames are shown; empty for nowhere. From the next frame on.
  void show_on(Feed feed);
  // How they are shown: mirrored, then turned clockwise by 0, 90, 180 or 270.
  void set_turn(int degrees, bool mirror);

 private:
  struct Impl;
  explicit Preview(std::shared_ptr<Impl> d);
  std::shared_ptr<Impl> d_;
};

}  // namespace acl::svc::camera

#endif  // ACL_SVC_CAMERA_PREVIEW_H
