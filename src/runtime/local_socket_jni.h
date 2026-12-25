// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design; unix(7), and android.net.LocalSocket as the
// Android SDK documents it. No GPL-3.0 sources.
#ifndef ACL_RUNTIME_LOCAL_SOCKET_JNI_H
#define ACL_RUNTIME_LOCAL_SOCKET_JNI_H

#include <jni.h>

namespace acl::runtime {

// android.net.LocalSocketImpl's native methods. False when the class is not on
// the boot classpath.
//
// An address in Android's abstract namespace is not one in the host's: that
// has no permissions, and any user of the machine could connect to an app's
// socket or take its name first. It is a socket file in
// $XDG_RUNTIME_DIR/a4l/local/<profile>/, a directory of the user's alone. The
// apps that share a data directory share the names, as those of one device
// do. A name is free again when its server is gone, as an abstract one is.
// Native code of an app that calls bind(2) or connect(2) with an abstract
// address itself has the host's namespace and does not meet these.
bool register_local_socket_natives(JNIEnv* env);

}  // namespace acl::runtime

#endif  // ACL_RUNTIME_LOCAL_SOCKET_JNI_H
