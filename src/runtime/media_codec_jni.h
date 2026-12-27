// SPDX-License-Identifier: Apache-2.0
// Provenance: android.media.MediaCodec native contract from AOSP
// frameworks/base/media/java/android/ media/MediaCodec.java (the Java-declared
// native method names/signatures + the mNativeContext field) and the MediaCodec
// buffer/state model from the SDK docs. The native underside of the REAL
// vendored android.media.MediaCodec, driving a4l's media::CodecDecoder
// (zero-copy VAAPI/V4L2 decode) into the configured output Surface's
// ImageReader BufferQueue via queue_imported ([[flutter-texture-bridge]] M5).
// No GPL-3.0 sources.
#ifndef ACL_RUNTIME_MEDIA_CODEC_JNI_H
#define ACL_RUNTIME_MEDIA_CODEC_JNI_H

#include <jni.h>

#include "acl_config.h"

#if ACL_HAVE_GL
#include <cstdint>
#include <functional>

#include "gfx/dmabuf_frame.h"
#endif

namespace acl::runtime {

// Register a4l's native underside for android.media.MediaCodec over
// media::CodecDecoder. No-op (and harmless) when the class isn't on the
// classpath or GL/FFmpeg is unavailable. Called from the libmedia_jni.so load
// interception, alongside register_image_reader_natives.
void register_media_codec_natives(JNIEnv* env);

// Register a4l's native underside for android.media.MediaCodecList — advertises
// a4l's HW decoder so media3/ExoPlayer's MediaCodecUtil discovers it (the gate
// before it creates a MediaCodec).
void register_media_codec_list_natives(JNIEnv* env);

// Register android.media.MediaMetadataRetriever over media::probe_media: a
// file's duration, size, rotation and tracks. It makes no pictures. No-op
// without FFmpeg.
void register_media_metadata_retriever_natives(JNIEnv* env);

#if ACL_HAVE_GL
// What shows decoded frames on the SurfaceTexture with this id
// (image_reader_texture_of), as a codec here does. Empty without a decoder in
// this build.
std::function<void(const gfx::DmabufFrame&, std::int64_t)> surface_texture_feed(
    jlong st_id);

// What shows frames on `surface`: one from another process, one made from a
// SurfaceTexture, or a SurfaceView's, on the video plane. For the camera's
// preview. Empty for a null one, and without a decoder in this build.
std::function<void(const gfx::DmabufFrame&, std::int64_t)> surface_feed(
    JNIEnv* env,
    jobject surface);
#endif

}  // namespace acl::runtime

#endif  // ACL_RUNTIME_MEDIA_CODEC_JNI_H
