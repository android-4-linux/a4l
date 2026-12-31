// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l. No GPL-3.0 sources.
//
// What a4l and its camera module (libacl-camera.so) say to each other. The
// module is all of a4l that is linked with libcamera, whose C++ interface
// changes with each of its releases: a4l loads the module when an app first
// asks for a camera, and runs without one. The interface is plain C, so that a
// module can be built on its own for the libcamera a system has.
#ifndef ACL_SVC_CAMERA_MODULE_H
#define ACL_SVC_CAMERA_MODULE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Changes with every change below. a4l takes no module of another.
#define ACL_CAMERA_MODULE_ABI 1

typedef struct acl_camera acl_camera;                // a camera
typedef struct acl_camera_stream acl_camera_stream;  // its frames, set up

enum acl_camera_location {
  ACL_CAMERA_UNKNOWN = 0,
  ACL_CAMERA_FRONT = 1,
  ACL_CAMERA_BACK = 2,
  ACL_CAMERA_EXTERNAL = 3
};

typedef struct acl_camera_desc {
  const char* id;
  const char* model;  // "" where it has none
  int32_t location;   // acl_camera_location
  int32_t rotation;   // counterclockwise, in degrees
} acl_camera_desc;

typedef struct acl_camera_want {
  uint32_t width, height;
  uint32_t buffers;
  int32_t still;  // a photo, not a preview
  double min_fps, max_fps;
} acl_camera_want;

typedef struct acl_camera_layout {
  uint32_t stride;
  uint32_t buffers;  // at most ACL_CAMERA_MAX_BUFFERS
  uint32_t fourcc;   // DRM_FORMAT_NV12 or DRM_FORMAT_YUYV
  int32_t matrix;    // as gfx::DmabufFrame::yuv_matrix
  int32_t full_range;
  char text[96];  // for the log
} acl_camera_layout;
#define ACL_CAMERA_MAX_BUFFERS 32

typedef struct acl_camera_plane {
  int32_t fd;  // the module's, open for as long as the stream is
  uint32_t offset, length;
} acl_camera_plane;

typedef struct acl_camera_frame {
  uint32_t buffer;
  int32_t ok;         // 0: nothing usable in it; to be queued again
  int32_t settled;    // the camera says its exposure has settled
  int64_t timestamp;  // of the capture, in nanoseconds
} acl_camera_frame;

typedef struct acl_camera_module {
  uint32_t abi;                  // ACL_CAMERA_MODULE_ABI
  const char* (*version)(void);  // libcamera's

  // Each camera there is. 0, or a negative errno where libcamera does not
  // start.
  int (*list)(void* to, void (*each)(void* to, const acl_camera_desc* desc));

  // The camera `id`, held for the caller alone with `acquire`. NULL and *error
  // -ENODEV or -EBUSY. While a camera is open all of libcamera's devices are.
  acl_camera* (*open)(const char* id, int acquire, int* error);
  void (*close)(acl_camera* camera);

  // The sizes of the formats a4l reads (YUYV, NV12).
  void (*sizes)(acl_camera* camera,
                int still,
                void* to,
                void (*each)(void* to, uint32_t width, uint32_t height));
  // The shortest and longest time for a frame, in microseconds. 0 where the
  // camera does not say.
  int (*frame_times)(acl_camera* camera, int64_t* shortest, int64_t* longest);
  // The device numbers of what it is made of.
  void (*devices)(acl_camera* camera,
                  void* to,
                  void (*each)(void* to, int64_t device));

  // Sets the camera up. NULL, with the reason in `why`, where it does not give
  // the size asked for.
  acl_camera_stream* (*configure)(acl_camera* camera,
                                  const acl_camera_want* want,
                                  acl_camera_layout* layout,
                                  char* why,
                                  uint32_t why_size);
  // A buffer's planes: how many, and at most `max` of them in `planes`.
  uint32_t (*planes)(acl_camera_stream* stream,
                     uint32_t buffer,
                     acl_camera_plane* planes,
                     uint32_t max);
  // Starts the camera. `frame` is called on a thread of libcamera's, never
  // after stop() has returned. 0 or a negative errno.
  int (*start)(acl_camera_stream* stream,
               void* to,
               void (*frame)(void* to, const acl_camera_frame* frame));
  // Gives the camera a buffer to fill. 0 or a negative errno.
  int (*queue)(acl_camera_stream* stream, uint32_t buffer);
  // A second stop() has no effect.
  void (*stop)(acl_camera_stream* stream);
  void (*release)(acl_camera_stream* stream);  // stopped
} acl_camera_module;

// The one function a module exports.
#define ACL_CAMERA_MODULE_ENTRY "acl_camera_module_v"
typedef const acl_camera_module* (*acl_camera_module_entry)(void);

#ifdef __cplusplus
}
#endif

#endif  // ACL_SVC_CAMERA_MODULE_H
