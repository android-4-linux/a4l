// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l. No GPL-3.0 sources.
#ifndef ACL_RUNTIME_BINDER_LINK_JNI_H
#define ACL_RUNTIME_BINDER_LINK_JNI_H

#include <jni.h>

namespace acl::runtime {

// Binds Parcel.nativeWriteStrongBinder and nativeReadStrongBinder to
// HostBootstrap's binder handles, and org.acl.internal.BinderLink's natives:
// a Parcel's bytes and objects out and in, and messages over a socket with
// the file descriptors they carry.
void register_binder_natives(JNIEnv* env);

// Whether this thread is answering a call from another process, as
// Binder.isDirectlyHandlingTransaction() tells it. Clearing the calling
// identity leaves it true, as on Android.
bool binder_answering() noexcept;

}  // namespace acl::runtime

#endif  // ACL_RUNTIME_BINDER_LINK_JNI_H
