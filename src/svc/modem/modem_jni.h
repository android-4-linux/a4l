// SPDX-License-Identifier: Apache-2.0
// Provenance: a4l native seam binding org.acl.internal.ModemBridge to the
// svc/modem host backend (ModemManager). No GPL-3.0 sources.
#ifndef ACL_SVC_MODEM_MODEM_JNI_H
#define ACL_SVC_MODEM_MODEM_JNI_H

#include <jni.h>

namespace acl::modem {

// RegisterNatives on org.acl.internal.ModemBridge (nState). ModemManager is
// first asked when Java first calls it, so an app that never looks at the
// phone does not wait for it. Call once at host-ART boot.
void register_modem_natives(JNIEnv* env);

}  // namespace acl::modem

#endif  // ACL_SVC_MODEM_MODEM_JNI_H
