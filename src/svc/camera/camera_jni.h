// SPDX-License-Identifier: Apache-2.0
// Provenance: android.hardware.Camera's native contract from AOSP
// frameworks/base/core/java/android/hardware/Camera.java (the Java-declared
// native names and signatures, and CameraInfo's fields). No GPL-3.0 sources.
#ifndef ACL_SVC_CAMERA_CAMERA_JNI_H
#define ACL_SVC_CAMERA_CAMERA_JNI_H

#include <jni.h>

#include <functional>

#include "svc/camera/picture.h"
#include "svc/camera/preview.h"

namespace acl::svc::camera {

// Register a4l's native side of the framework's android.hardware.Camera over
// svc/camera: the cameras and what they are. The host libandroid_runtime has
// none, and an app asking found no implementation (UnsatisfiedLinkError);
// Zoom asks from its native code, where that ended the process. Harmless when
// the class is not on the classpath. `allowed` says whether the app may use a
// camera and is asked each time one is opened; empty, none is opened.
// `on_surface` and `on_texture` give what shows frames on a Surface and on a
// SurfaceTexture: the graphics are the runtime's.
using FeedFor = std::function<Feed(JNIEnv*, jobject)>;
// `on_reader` gives what takes each picture for a camera2 app's
// YUV_420_888 ImageReader; empty for any other surface.
using ReaderFeed = std::function<void(const Picture&, std::int64_t)>;
using ReaderFor = std::function<ReaderFeed(JNIEnv*, jobject)>;
void register_camera_natives(JNIEnv* env,
                             std::function<bool()> allowed,
                             FeedFor on_surface,
                             FeedFor on_texture,
                             ReaderFor on_reader);

}  // namespace acl::svc::camera

#endif  // ACL_SVC_CAMERA_CAMERA_JNI_H
