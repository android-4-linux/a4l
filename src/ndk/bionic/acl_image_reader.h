// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l. No GPL-3.0 sources.
//
// Image readers for the NDK's AImageReader (a4l's libmediandk.so). The shim
// library runs under bionic; a reader is a4l's buffer queue, host code, the
// one android.media.ImageReader has. These are the calls between them.
// libandroid.so holds the table (acl_image_reader_ops), the bionic runtime
// points it at trampolines that restore the host %fs, and the runtime
// supplies what the trampolines call.
//
// Plain C: compiled for bionic (C) and for the host (C++).
#ifndef ACL_NDK_BIONIC_ACL_IMAGE_READER_H_
#define ACL_NDK_BIONIC_ACL_IMAGE_READER_H_

#include <stdint.h>

struct acl_image_reader_ops {
  // A reader, or NULL if it cannot be made. A producer's frames set their
  // own size; a decoder's reach the reader as RGBA.
  void* (*create)(int32_t width, int32_t height, uint64_t usage);
  // No call for the reader may be in progress or follow.
  void (*destroy)(void* reader);
  // A new android.view.Surface (a local reference on the calling thread)
  // whose frames go to the reader. NULL on failure.
  void* (*surface)(void* reader);
  // The newest frame, as an AHardwareBuffer the reader keeps until
  // release(), or NULL when there is none. Older frames are dropped.
  void* (*acquire)(void* reader);
  void (*release)(void* reader, void* buffer);
  // 1 when a frame has arrived since the last call, 0 after `timeout_ms`
  // without one.
  int (*wait)(void* reader, int timeout_ms);
  // The picture's size in an acquired buffer, which may be smaller than the
  // buffer.
  void (*picture)(void* buffer, int32_t* width, int32_t* height);
};

#endif  // ACL_NDK_BIONIC_ACL_IMAGE_READER_H_
