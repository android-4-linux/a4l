// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design. No GPL-3.0 sources.
#ifndef ACL_RUNTIME_MEDIA_RECORDER_JNI_H
#define ACL_RUNTIME_MEDIA_RECORDER_JNI_H

#include <jni.h>

namespace acl::runtime {

// android.media.MediaRecorder's natives: sound to a file, from what
// AudioRecord hears. Recording a video is refused at setVideoSource.
void register_media_recorder_natives(JNIEnv* env);

}  // namespace acl::runtime

#endif  // ACL_RUNTIME_MEDIA_RECORDER_JNI_H
