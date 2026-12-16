// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l. No GPL-3.0 sources.
//
// Image decoding for the NDK's AImageDecoder (a4l's libjnigraphics.so). The
// shim library runs under bionic; a decoder is Skia's, in this library, which
// is host code. These are the calls between them. libandroid.so holds the
// table (acl_image_codec_ops), the bionic runtime points it at trampolines that
// restore the host %fs, and those call the table this library gives out
// (acl_graphics_image_codec).
//
// Every int result is an ANDROID_IMAGE_DECODER_* value of
// <android/imagedecoder.h>: 0, or a negative error.
//
// Plain C: compiled for bionic (C) and for the host (C++).
#ifndef ACL_GRAPHICS_JNI_IMAGE_CODEC_H_
#define ACL_GRAPHICS_JNI_IMAGE_CODEC_H_

#include <stddef.h>
#include <stdint.h>

struct acl_image_header {
  int32_t width, height;  // upright: the encoded orientation is applied
  int32_t format;         // ANDROID_BITMAP_FORMAT_*
  int32_t alpha_flags;    // ANDROID_BITMAP_FLAGS_ALPHA_*
  int32_t data_space;     // ADATASPACE_*
  const char* mime_type;  // never freed
};

struct acl_image_codec_ops {
  // `data` is not copied, and has to outlive the decoder.
  int (*create)(const void* data,
                size_t size,
                void** codec,
                struct acl_image_header* header);
  void (*destroy)(void* codec);
  int (*set_format)(void* codec, int32_t format);
  int (*set_unpremultiplied)(void* codec, int required);
  int (*set_data_space)(void* codec, int32_t data_space);
  int (*set_target_size)(void* codec, int32_t width, int32_t height);
  // All four 0: no crop.
  int (*set_crop)(void* codec,
                  int32_t left,
                  int32_t top,
                  int32_t right,
                  int32_t bottom);
  int (*sampled_size)(void* codec,
                      int sample_size,
                      int32_t* width,
                      int32_t* height);
  size_t (*minimum_stride)(void* codec);
  int (*decode)(void* codec, void* pixels, size_t stride, size_t size);
};

#endif  // ACL_GRAPHICS_JNI_IMAGE_CODEC_H_
