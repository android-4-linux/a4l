// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design (#155, "Transport: Binder in userspace").
// unix(7), SCM_RIGHTS and SO_PEERCRED. No GPL-3.0 sources.
//
// The app broker: one process per user that the a4l apps of that user
// connect to, so they can call each other's services over Binder links
// (org.acl.internal.BinderLink). It does three things:
//
//   - gives each package a uid of its own (10001-19999), kept in a file so
//     a package has the same uid every time;
//   - keeps the service names apps publish (ServiceManager.addService);
//   - when an app asks for a name another app published, makes a socket pair
//     and gives one end to each, with who the other is. Calls then go
//     between the two apps directly; the broker is not on the call path.
//
// It takes an app's pid from the socket (SO_PEERCRED), not from the app.
// All apps run as the same host user, so the broker tells them apart; it
// does not keep one from another.
//
// Not to be confused with the per-app broker of --split (the a4l process
// that runs a confined app process; docs/split-process-art.md).
#ifndef ACL_BROKER_BROKER_H
#define ACL_BROKER_BROKER_H

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace acl::broker {

// Wire, on a SOCK_SEQPACKET connection. Every datagram is u32 frame (1: the
// message follows), then u32 type and the fields of that type, little-endian;
// a string is u32 length then UTF-8 bytes. This framing is BinderLink's, so
// the Java side reads it with the link's own natives.
inline constexpr std::uint32_t kVersion = 3;
inline constexpr std::uint32_t kFrame = 1;
enum Msg : std::uint32_t {
  // app -> broker: u32 version, string package, then how to start the app
  // again (launch.h): string apk (empty: not to be started), u32 count and
  // that many strings of options, u32 count and that many NAME=value
  // strings. Answered by Registered.
  Register = 1,
  // broker -> app: u32 uid, u32 app id.
  Registered = 2,
  // app -> broker: string name. Not answered.
  Publish = 3,
  // app -> broker: u64 request, string name. Answered by LookedUp.
  Lookup = 4,
  // broker -> app: u64 request, u32 status, u32 app id, u32 uid, u32 pid;
  // with status kLinkNew, the app's end of a new link as SCM_RIGHTS.
  LookedUp = 5,
  // broker -> app: u32 app id, u32 uid, u32 pid, and the app's end of a new
  // link that another app asked for. Sent before that app's LookedUp.
  Connect = 6,
};
enum LookupStatus : std::uint32_t {
  kLinkNew = 0,       // a link to the app that published the name comes with
  kLinkExisting = 1,  // the two apps have a link already: use it
  kNotFound = 2,      // no app has published the name
  kSelf = 3,          // the asking app published it itself
  kStarting = 4,      // the broker starts the app: a second LookedUp, with the
                      // same request, answers when it registers
};

// How long the broker waits for an app it started to register before it
// answers the lookups that wait on it with kNotFound.
inline constexpr int kStartTimeoutMs = 50'000;

inline constexpr std::size_t kMaxName = 255;
// A name with this prefix and a package after it is that package's app, not
// a published service: Lookup finds the app by it (bindService to another
// app's service starts there), and Publish of one is refused. When the app
// is not running and has registered before, the broker starts it in the
// background (`a4l run --background`) and answers once it registers.
inline constexpr std::string_view kAppPrefix = "a4l.app:";
inline constexpr std::uint32_t kFirstUid = 10001;
inline constexpr std::uint32_t kLastUid = 19999;

// Whether `name` can be a package name the broker keeps: letters, digits,
// '.' and '_', not empty, at most kMaxName bytes.
bool valid_package(std::string_view name);

// $XDG_RUNTIME_DIR/a4l/broker.sock, or empty if XDG_RUNTIME_DIR is not set.
std::string default_socket_path();
// $XDG_DATA_HOME/a4l/uids (or ~/.local/share/a4l/uids), or empty.
std::string default_uids_path();

// `a4l broker [--socket=PATH] [--uids=PATH] [--launch=DIR]`: runs until
// SIGTERM or SIGINT. Launch records go in DIR, by default "launch" beside
// the uid file.
int run(int argc, const char* const* argv);

// For `a4l run`: when ACL_BROKER is set (a socket path, or "1" for the
// default one), registers `package` with the broker before the VM starts,
// sets ACL_APP_UID to the uid it gives and ACL_BROKER_FD to the connection
// for BinderLink. `apk` and `run_args` (a4l run's arguments) and this
// process's environment tell the broker how to start the app again
// (launch.h). Returns false, and changes nothing, when there is no broker to
// register with; the app then runs on its own, as without one.
bool register_app(const std::string& package,
                  const std::string& apk,
                  const std::vector<std::string>& run_args);

}  // namespace acl::broker

#endif  // ACL_BROKER_BROKER_H
