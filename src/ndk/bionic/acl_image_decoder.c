// SPDX-License-Identifier: Apache-2.0
// Provenance: signatures and error rules from the NDK
// <android/imagedecoder.h> (AOSP, Apache-2.0). No GPL-3.0 sources.
//
// AImageDecoder, part of the staged libjnigraphics.so: pictures decoded
// without Java, on any thread. Google Maps and YouTube link these calls. The
// decoding is Skia's, host code reached through acl_image_codec_ops
// (tools/aosp/graphics_jni/image_codec.h); where the runtime gave no table,
// every format is unsupported and an app falls back to its own decoder.
//
// An animation is shown as its first frame: AImageDecoder_isAnimated() says it
// is not one, and the frame calls answer as for a still picture.
#include <android/asset_manager.h>
#include <android/bitmap.h>
#include <android/imagedecoder.h>
#include <android/rect.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../../../tools/aosp/graphics_jni/image_codec.h"

#define EXPORT __attribute__((visibility("default")))

// In libandroid.so, set by the runtime.
extern const struct acl_image_codec_ops* acl_image_codec_ops;

struct AImageDecoder {
  void* codec;
  void* owned;  // the encoded bytes, where they were read from a file
  struct acl_image_header header;
};

struct AImageDecoderFrameInfo {
  ARect rect;
  bool alpha;
};

// The header is the decoder's, and goes with it.
static const struct acl_image_header* header_of(
    const AImageDecoderHeaderInfo* info) {
  return &((const struct AImageDecoder*)info)->header;
}

// Takes `owned`, also on failure.
static int create(const void* data,
                  size_t size,
                  void* owned,
                  AImageDecoder** out) {
  int r = ANDROID_IMAGE_DECODER_UNSUPPORTED_FORMAT;
  AImageDecoder* d = NULL;
  if (acl_image_codec_ops != NULL) {
    r = ANDROID_IMAGE_DECODER_INTERNAL_ERROR;
    d = (AImageDecoder*)calloc(1, sizeof(*d));
  }
  if (d != NULL)
    r = acl_image_codec_ops->create(data, size, &d->codec, &d->header);
  if (r != ANDROID_IMAGE_DECODER_SUCCESS) {
    free(d);
    free(owned);
    return r;
  }
  d->owned = owned;
  *out = d;
  return r;
}

EXPORT int AImageDecoder_createFromBuffer(const void* buffer,
                                          size_t length,
                                          AImageDecoder** outDecoder) {
  if (buffer == NULL || length == 0 || outDecoder == NULL)
    return ANDROID_IMAGE_DECODER_BAD_PARAMETER;
  *outDecoder = NULL;
  return create(buffer, length, NULL, outDecoder);
}

EXPORT int AImageDecoder_createFromAAsset(AAsset* asset,
                                          AImageDecoder** outDecoder) {
  if (asset == NULL || outDecoder == NULL)
    return ANDROID_IMAGE_DECODER_BAD_PARAMETER;
  *outDecoder = NULL;
  // The app keeps the asset open for as long as the decoder.
  const void* data = AAsset_getBuffer(asset);
  const off64_t size = AAsset_getLength64(asset);
  if (data == NULL || size <= 0)
    return ANDROID_IMAGE_DECODER_INVALID_INPUT;
  return create(data, (size_t)size, NULL, outDecoder);
}

// From where the descriptor stands to the end of the file. Read whole, with
// pread: the descriptor is the app's, and its position does not move.
EXPORT int AImageDecoder_createFromFd(int fd, AImageDecoder** outDecoder) {
  if (fd <= 0 || outDecoder == NULL)
    return ANDROID_IMAGE_DECODER_BAD_PARAMETER;
  *outDecoder = NULL;
  struct stat st;
  const off64_t start = lseek64(fd, 0, SEEK_CUR);
  if (start < 0 || fstat(fd, &st) != 0)
    return ANDROID_IMAGE_DECODER_BAD_PARAMETER;
  if (st.st_size <= start)
    return ANDROID_IMAGE_DECODER_INVALID_INPUT;
  const size_t size = (size_t)(st.st_size - start);
  char* data = (char*)malloc(size);
  if (data == NULL)
    return ANDROID_IMAGE_DECODER_INTERNAL_ERROR;
  size_t have = 0;
  while (have < size) {
    const ssize_t n =
        pread64(fd, data + have, size - have, start + (off64_t)have);
    if (n < 0 && errno == EINTR)
      continue;
    if (n < 0) {
      free(data);
      return ANDROID_IMAGE_DECODER_SEEK_ERROR;
    }
    if (n == 0)
      break;  // cut short since fstat: decoded as far as it goes
    have += (size_t)n;
  }
  return create(data, have, data, outDecoder);
}

EXPORT void AImageDecoder_delete(AImageDecoder* d) {
  if (d == NULL)
    return;
  acl_image_codec_ops->destroy(d->codec);
  free(d->owned);
  free(d);
}

EXPORT int AImageDecoder_setAndroidBitmapFormat(AImageDecoder* d,
                                                int32_t format) {
  return d == NULL ? ANDROID_IMAGE_DECODER_BAD_PARAMETER
                   : acl_image_codec_ops->set_format(d->codec, format);
}

EXPORT int AImageDecoder_setUnpremultipliedRequired(AImageDecoder* d,
                                                    bool required) {
  return d == NULL
             ? ANDROID_IMAGE_DECODER_BAD_PARAMETER
             : acl_image_codec_ops->set_unpremultiplied(d->codec, required);
}

EXPORT int AImageDecoder_setDataSpace(AImageDecoder* d, int32_t dataspace) {
  return d == NULL ? ANDROID_IMAGE_DECODER_BAD_PARAMETER
                   : acl_image_codec_ops->set_data_space(d->codec, dataspace);
}

EXPORT int AImageDecoder_setTargetSize(AImageDecoder* d,
                                       int32_t width,
                                       int32_t height) {
  return d == NULL
             ? ANDROID_IMAGE_DECODER_BAD_PARAMETER
             : acl_image_codec_ops->set_target_size(d->codec, width, height);
}

EXPORT int AImageDecoder_setCrop(AImageDecoder* d, ARect crop) {
  return d == NULL
             ? ANDROID_IMAGE_DECODER_BAD_PARAMETER
             : acl_image_codec_ops->set_crop(d->codec, crop.left, crop.top,
                                             crop.right, crop.bottom);
}

EXPORT int AImageDecoder_computeSampledSize(const AImageDecoder* d,
                                            int sampleSize,
                                            int32_t* width,
                                            int32_t* height) {
  if (d == NULL || sampleSize < 1 || width == NULL || height == NULL)
    return ANDROID_IMAGE_DECODER_BAD_PARAMETER;
  return acl_image_codec_ops->sampled_size(d->codec, sampleSize, width, height);
}

EXPORT size_t AImageDecoder_getMinimumStride(AImageDecoder* d) {
  return d == NULL ? 0 : acl_image_codec_ops->minimum_stride(d->codec);
}

EXPORT int AImageDecoder_decodeImage(AImageDecoder* d,
                                     void* pixels,
                                     size_t stride,
                                     size_t size) {
  if (d == NULL || pixels == NULL || stride == 0)
    return ANDROID_IMAGE_DECODER_BAD_PARAMETER;
  return acl_image_codec_ops->decode(d->codec, pixels, stride, size);
}

// ── What the header says ─────────────────────────────────────────────────────

EXPORT const AImageDecoderHeaderInfo* AImageDecoder_getHeaderInfo(
    const AImageDecoder* d) {
  return (const AImageDecoderHeaderInfo*)d;
}
EXPORT int32_t
AImageDecoderHeaderInfo_getWidth(const AImageDecoderHeaderInfo* info) {
  return info == NULL ? 0 : header_of(info)->width;
}
EXPORT int32_t
AImageDecoderHeaderInfo_getHeight(const AImageDecoderHeaderInfo* info) {
  return info == NULL ? 0 : header_of(info)->height;
}
EXPORT const char* AImageDecoderHeaderInfo_getMimeType(
    const AImageDecoderHeaderInfo* info) {
  return info == NULL ? NULL : header_of(info)->mime_type;
}
EXPORT int32_t AImageDecoderHeaderInfo_getAndroidBitmapFormat(
    const AImageDecoderHeaderInfo* info) {
  return info == NULL ? ANDROID_BITMAP_FORMAT_NONE : header_of(info)->format;
}
EXPORT int AImageDecoderHeaderInfo_getAlphaFlags(
    const AImageDecoderHeaderInfo* info) {
  return info == NULL ? ANDROID_IMAGE_DECODER_BAD_PARAMETER
                      : header_of(info)->alpha_flags;
}
EXPORT int32_t
AImageDecoderHeaderInfo_getDataSpace(const AImageDecoderHeaderInfo* info) {
  return info == NULL ? ANDROID_IMAGE_DECODER_BAD_PARAMETER
                      : header_of(info)->data_space;
}

// ── Frames: one ──────────────────────────────────────────────────────────────

EXPORT bool AImageDecoder_isAnimated(AImageDecoder* d) {
  (void)d;
  return false;
}
EXPORT int32_t AImageDecoder_getRepeatCount(AImageDecoder* d) {
  return d == NULL ? ANDROID_IMAGE_DECODER_BAD_PARAMETER : 0;
}
// Both are an error for a picture that is not animated.
EXPORT int AImageDecoder_advanceFrame(AImageDecoder* d) {
  (void)d;
  return ANDROID_IMAGE_DECODER_BAD_PARAMETER;
}
EXPORT int AImageDecoder_rewind(AImageDecoder* d) {
  (void)d;
  return ANDROID_IMAGE_DECODER_BAD_PARAMETER;
}
EXPORT void AImageDecoder_setInternallyHandleDisposePrevious(AImageDecoder* d,
                                                             bool handle) {
  (void)d;
  (void)handle;
}
EXPORT AImageDecoderFrameInfo* AImageDecoderFrameInfo_create(void) {
  return (AImageDecoderFrameInfo*)calloc(1, sizeof(AImageDecoderFrameInfo));
}
EXPORT void AImageDecoderFrameInfo_delete(AImageDecoderFrameInfo* info) {
  free(info);
}
EXPORT int AImageDecoder_getFrameInfo(AImageDecoder* d,
                                      AImageDecoderFrameInfo* info) {
  if (d == NULL || info == NULL)
    return ANDROID_IMAGE_DECODER_BAD_PARAMETER;
  info->rect = (ARect){0, 0, d->header.width, d->header.height};
  info->alpha = d->header.alpha_flags != ANDROID_BITMAP_FLAGS_ALPHA_OPAQUE;
  return ANDROID_IMAGE_DECODER_SUCCESS;
}
EXPORT int64_t
AImageDecoderFrameInfo_getDuration(const AImageDecoderFrameInfo* info) {
  return info == NULL ? ANDROID_IMAGE_DECODER_BAD_PARAMETER : 0;
}
EXPORT ARect
AImageDecoderFrameInfo_getFrameRect(const AImageDecoderFrameInfo* info) {
  return info == NULL ? (ARect){0, 0, 0, 0} : info->rect;
}
EXPORT bool AImageDecoderFrameInfo_hasAlphaWithinBounds(
    const AImageDecoderFrameInfo* info) {
  return info != NULL && info->alpha;
}
EXPORT int32_t
AImageDecoderFrameInfo_getDisposeOp(const AImageDecoderFrameInfo* info) {
  return info == NULL ? ANDROID_IMAGE_DECODER_BAD_PARAMETER
                      : ANDROID_IMAGE_DECODER_DISPOSE_OP_NONE;
}
EXPORT int32_t
AImageDecoderFrameInfo_getBlendOp(const AImageDecoderFrameInfo* info) {
  return info == NULL ? ANDROID_IMAGE_DECODER_BAD_PARAMETER
                      : ANDROID_IMAGE_DECODER_BLEND_OP_SRC;
}

EXPORT const char* AImageDecoder_resultToString(int result) {
  static const char* const kNames[] = {
      "ANDROID_IMAGE_DECODER_SUCCESS",
      "ANDROID_IMAGE_DECODER_INCOMPLETE",
      "ANDROID_IMAGE_DECODER_ERROR",
      "ANDROID_IMAGE_DECODER_INVALID_CONVERSION",
      "ANDROID_IMAGE_DECODER_INVALID_SCALE",
      "ANDROID_IMAGE_DECODER_BAD_PARAMETER",
      "ANDROID_IMAGE_DECODER_INVALID_INPUT",
      "ANDROID_IMAGE_DECODER_SEEK_ERROR",
      "ANDROID_IMAGE_DECODER_INTERNAL_ERROR",
      "ANDROID_IMAGE_DECODER_UNSUPPORTED_FORMAT",
      "ANDROID_IMAGE_DECODER_FINISHED",
      "ANDROID_IMAGE_DECODER_INVALID_STATE",
  };
  const int n = (int)(sizeof(kNames) / sizeof(kNames[0]));
  return result <= 0 && result > -n ? kNames[-result] : NULL;
}
