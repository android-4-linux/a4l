// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code; android.renderscript's natives as AOSP's
// frameworks/base/rs/java/android/renderscript/RenderScript.java declares them
// (Apache-2.0). No GPL-3.0 sources.
#ifndef ACL_RUNTIME_RENDERSCRIPT_JNI_H_
#define ACL_RUNTIME_RENDERSCRIPT_JNI_H_

#include <jni.h>

namespace acl::runtime {

// android.renderscript.RenderScript's natives, a4l's own: what an app needs to
// blur a Bitmap with ScriptIntrinsicBlur. RenderScript's class initializer
// loads librs_jni, which a4l does not have; the load of that library is taken
// as done once these are registered (jvm_vm.cpp). Contexts, elements, types
// and allocations are held here, on the heap; the blur runs on the CPU
// (rs_blur.h). Every other intrinsic, and an app's own script, fails with an
// RSRuntimeException that says so; natives not registered here fail with an
// UnsatisfiedLinkError naming them.
void register_renderscript_natives(JNIEnv* env);

}  // namespace acl::runtime

#endif  // ACL_RUNTIME_RENDERSCRIPT_JNI_H_
