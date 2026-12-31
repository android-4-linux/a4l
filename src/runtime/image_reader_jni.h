// SPDX-License-Identifier: Apache-2.0
// Provenance: JNI Functions docs (RegisterNatives); android.media.ImageReader
// native contract from AOSP
// frameworks/base/media/java/android/media/ImageReader.java (the Java-declared
// native method names/signatures + the mNativeContext/mNativeBuffer fields it
// documents as "used by native code"). The native underside of the REAL
// vendored android.media.ImageReader, over gfx::BufferQueue
// ([[flutter-texture-bridge]] M3c). No GPL-3.0 sources.
#ifndef ACL_RUNTIME_IMAGE_READER_JNI_H
#define ACL_RUNTIME_IMAGE_READER_JNI_H

#include <jni.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include "acl_config.h"
#if ACL_HAVE_GL
#include "gfx/buffer_queue.h"
#endif

namespace acl::runtime {

// Register a4l's native underside for android.media.ImageReader + its
// $SurfaceImage over a gfx::BufferQueue (dma-buf pool). No-op (and harmless)
// when the classes aren't on the classpath or GL is unavailable. Called from
// register_acl_supplemental_natives.
void register_image_reader_natives(JNIEnv* env);
// The part of it that lets native code use a Surface as an ANativeWindow. A
// process that receives a Surface from another may touch no media class, whose
// initializer is what registers the rest.
void install_surface_windows(JNIEnv* env);

#if ACL_HAVE_GL
// An image an app reads the bytes of, from an ImageReader of ImageFormat.JPEG
// (one plane) or YUV_420_888 (Y, U, V).
struct ImageBytes {
  struct Plane {
    std::size_t offset = 0, size = 0;  // in `data`
    int row_stride = 0, pixel_stride = 0;
  };
  unsigned width = 0, height = 0;
  int format = 0;  // ImageFormat's
  std::int64_t timestamp = 0;
  std::vector<std::uint8_t> data;
  std::vector<Plane> planes;
};

// Gives such images to the reader `surface` is of. `push` is empty for any
// other surface; it may be called on any thread, and does nothing once the
// reader is closed.
struct ByteReader {
  int format = 0;
  std::function<void(std::unique_ptr<ImageBytes>)> push;
};
ByteReader image_reader_bytes(JNIEnv* env, jobject surface);

// What a camera asks of a surface it is to fill (SurfaceUtils): a reader's
// format, size and usage, or a view's, which is ImageFormat.PRIVATE. A view
// whose size is not known is 1920x1080.
struct SurfaceShape {
  int format = 0x22;
  int width = 1920, height = 1080;
  std::int64_t usage = 0x100;  // USAGE_GPU_SAMPLED_IMAGE
};
SurfaceShape surface_shape(JNIEnv* env, jobject surface);

// Bind SurfaceUtils's natives and CameraDeviceUser.nGiveJpeg.
void register_camera_surface_natives(JNIEnv* env);

// Resolve an android.view.Surface (created by ImageReader.getSurface) to its
// BufferQueue, or nullptr if it isn't a live a4l ImageReader surface. The
// MediaCodec zero-copy output path uses this to queue_imported() decoded frames
// into the reader (releaseOutputBuffer(render=true)).
gfx::BufferQueue* image_reader_queue_from_surface(JNIEnv* env, jobject surface);

// Create a bare producer context (a ReaderCtx over a fresh BufferQueue,
// registered like an ImageReader's so image_reader_queue_from_surface accepts
// it) and return it as the native handle for a Surface.mNativeObject. Used for
// a SurfaceView's video surface and by Surface.nativeCreateFromSurfaceTexture,
// so MediaCodec has a valid, decodable output surface. `surface_texture_id`
// is the SurfaceTexture's id in graphics_jni (acl_graphics_surfacetexture_id)
// for the latter, 0 for the former. Returns 0 on failure.
jlong image_reader_make_producer(JNIEnv* env,
                                 int w,
                                 int h,
                                 jlong surface_texture_id = 0);

// The graphics_jni id of the SurfaceTexture `surface` was made from
// (new Surface(SurfaceTexture)), or 0 for any other surface. A decoder writing
// to such a surface sends its frames to that SurfaceTexture, by this id.
jlong image_reader_texture_from_surface(JNIEnv* env, jobject surface);
// The same by what that Surface holds in mNativeObject.
jlong image_reader_texture_of(jlong native_object);

// Where the size an app gave a SurfaceTexture (setDefaultBufferSize) is found,
// by what a Surface made on it holds. Returns false for one with none. A camera
// takes it for the size of picture the app wants. Set once, at startup.
using TextureSizeFn = bool (*)(JNIEnv* env,
                               jlong native_object,
                               int* w,
                               int* h);
void image_reader_set_texture_size(TextureSizeFn fn);

// What `surface` holds in Surface.mNativeObject, as it is: a reader's context,
// the token a4l gives the Surface of a GL view on the plane
// (HostBootstrap.GL_PLANE_SURFACE), or 0. For telling these apart, not for use
// as a pointer.
jlong image_reader_surface_native_object(JNIEnv* env, jobject surface);

// Back the NDK's AImageReader (a4l's libmediandk.so) with readers of this
// kind. At startup: an app's native code may make one before any Java
// ImageReader exists.
void install_ndk_image_readers(JavaVM* vm);

// Whether `window`, an ANativeWindow native code has, is an open reader's, and
// its size. Any pointer may be asked about.
bool image_reader_window_size(const void* window, int* w, int* h);
// Queue `frame` to the reader that window is of, soon, with BufferQueue's
// `on_done`. Takes the reference. False, with nothing called, for any other.
bool image_reader_window_queue(const void* window,
                               ::AHardwareBuffer* frame,
                               std::function<void()> on_done);

// Whether the reader that owns `queue` takes a decoder's frames as RGBA and
// not as the decoder made them. An NDK reader does: its consumer imports the
// buffer into its own GPU context, where a decoder's YUV layout may not go.
bool image_reader_queue_wants_rgb(const gfx::BufferQueue* queue);
#endif

}  // namespace acl::runtime

#endif  // ACL_RUNTIME_IMAGE_READER_JNI_H
