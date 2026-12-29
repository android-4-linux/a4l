// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design. No GPL-3.0 sources.
#ifndef ACL_RUNTIME_CAMCORDER_PROFILE_JNI_H
#define ACL_RUNTIME_CAMCORDER_PROFILE_JNI_H

#include <jni.h>

namespace acl::runtime {

// android.media.CamcorderProfile's natives: the video qualities of the host's
// cameras. CameraX reads them before it opens a camera.
void register_camcorder_profile_natives(JNIEnv* env);

}  // namespace acl::runtime

#endif  // ACL_RUNTIME_CAMCORDER_PROFILE_JNI_H
