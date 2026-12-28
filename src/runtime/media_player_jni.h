// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design. No GPL-3.0 sources.
#ifndef ACL_RUNTIME_MEDIA_PLAYER_JNI_H
#define ACL_RUNTIME_MEDIA_PLAYER_JNI_H

#include <jni.h>

namespace acl::runtime {

// android.media.MediaPlayer's natives: the sound of a file or of an app's
// MediaDataSource. A video's picture is not shown, and an address is refused.
void register_media_player_natives(JNIEnv* env);

}  // namespace acl::runtime

#endif  // ACL_RUNTIME_MEDIA_PLAYER_JNI_H
