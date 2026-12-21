// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code. No GPL-3.0 sources.
//
// /system for an app, where the machine has none. Android code and the native
// engines apps carry read fonts and the CA store at fixed paths: /system/etc/
// fonts.xml and the faces it names, /system/fonts, /fonts, /system/etc/
// security/cacerts. A WebView crashes as Chromium starts without the fonts
// there, and a native engine (Flutter) draws no text.
//
// This gives the calling process, and what it starts, a root of its own: the
// machine's top-level directories bound as they are, and the runtime's
// system/ at /system and its fonts at /fonts, read-only. Nothing changes on
// the machine; the namespace goes with the process. It is what bubblewrap
// does for tools/run-apk.sh, done here for a machine with no bubblewrap.
//
// With `user_namespace` false it needs CAP_SYS_ADMIN (root, which a board
// often runs as). With it true it needs unprivileged user namespaces and a
// process of one thread, which a4l is not even at main (a library's
// constructor may start one): a child just forked is. Either way exec
// afterwards: until then the namespace is the calling thread's alone.
#pragma once

#include <string>

namespace acl::runtime {

// Bind `system_dir` (a staged runtime's system/) at /system and its fonts at
// /fonts in a new root for this process. `tzdata_dir`, when not empty, goes
// at /apex/com.android.tzdata if the machine has no /apex. `app_data_root`,
// when not empty, is the directory a4l keeps each app's data in, one
// directory a package: it goes at /data/data, writable, if the machine has
// no /data of its own, so that an app that builds /data/data/<package> from
// a literal writes to its data directory and not to the new root, which is
// memory. False with `why` set when it could not, and then this process's
// view of the machine is as it was.
bool bind_system_root(const std::string& system_dir,
                      const std::string& tzdata_dir,
                      const std::string& app_data_root,
                      bool user_namespace,
                      std::string& why);

}  // namespace acl::runtime
