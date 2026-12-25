// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design (#155, "Transport: Binder in userspace").
// unix(7), SCM_RIGHTS and SO_PEERCRED. No GPL-3.0 sources.
//
// The app broker: one process per user that the a4l apps of that user
// connect to, so they can call each other's services over Binder links
// (org.acl.internal.BinderLink). It does four things:
//
//   - gives each package a uid of its own (10001-19999), kept in a file so
//     a package has the same uid every time;
//   - keeps the service names apps publish (ServiceManager.addService);
//   - when an app asks for a name another app published, makes a socket pair
//     and gives one end to each, with who the other is. Calls then go
//     between the two apps directly; the broker is not on the call path;
//   - keeps which app has the authenticator for each account type, so the
//     accounts it has are found by the others (AccountManager). The accounts
//     stay in that app.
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
inline constexpr std::uint32_t kVersion = 11;
inline constexpr std::uint32_t kFrame = 1;
// The most session variables an Open carries.
inline constexpr std::size_t kMaxSessionEnv = 16;
enum Msg : std::uint32_t {
  // app -> broker: u32 version, string package, string process (empty: the
  // package's main process; else "<package>:<name>", one of its others), then
  // how to start the app again (launch.h): string apk (empty: not to be
  // started), u32 count and that many strings of options, u32 count and that
  // many NAME=value strings. Answered by Registered. Only a main process's
  // record is kept; another process is started from it with --process.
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
  // app -> broker: u64 request. Answered by Processes.
  ListProcesses = 7,
  // broker -> app: u64 request, u32 count, and that many of: string process,
  // u32 pid. The asking app's package's processes that have registered, its
  // own among them (ActivityManager.getRunningAppProcesses).
  Processes = 8,
  // app -> broker: u64 request, string package. Answered by Package.
  FindPackage = 9,
  // broker -> app: u64 request, u32 status (kFound or kNotFound); when found,
  // u32 uid, u32 version code, string version name, u32 min SDK, u32 target
  // SDK (0: the manifest states none), and the package's APK, opened
  // read-only, as SCM_RIGHTS: the app reads its signing certificates there,
  // as for its own. Another app's PackageManager.getPackageInfo: a package is
  // installed when it is in the package directory (installed.h), where the
  // APK is its newest version's base and the package gets a uid if it had
  // none, or when it has registered and its recorded APK still is that
  // package. As on Android, any app may read another's APK.
  Package = 10,
  // app -> broker: string account type, which the app's manifest has an
  // authenticator for. Not answered. Taken from a package's main process
  // only; the first package to name a type keeps it while it is installed.
  OwnAccountType = 11,
  // app -> broker: u64 request. Answered by AccountTypes.
  ListAccountTypes = 12,
  // broker -> app: u64 request, u32 count, and that many of: string account
  // type, string package.
  AccountTypes = 13,
  // app -> broker: u64 request. Answered by Packages.
  ListPackages = 14,
  // broker -> app: u64 request, u32 count, and that many strings: the packages
  // in the package directory and those with a process registered, sorted, as
  // many as one datagram holds (PackageManager.getInstalledPackages). Each is
  // then asked for with FindPackage.
  Packages = 15,
  // app -> broker: u64 request, string package. Removes a package from the
  // package directory for the app that installed it: its processes are
  // stopped, and its data, cache and launch record deleted with it. Answered
  // by Uninstalled.
  Uninstall = 16,
  // broker -> app: u64 request, u32 UninstallStatus, u32 the uid the package
  // had (0: none).
  Uninstalled = 17,
  // any process of the user -> broker, as a connection's first message, in
  // place of Register: u32 version, string package, string link, u32 count
  // and that many NAME=value strings of the asker's session (session_env).
  // Shows the app, or with a link (valid_link; empty for none) has it open
  // the link, as a browser hands one to the app that claims it. For
  // `a4l open` and the desktop entry an install writes: an app whose
  // main process runs is sent Show; one that does not is started as a lookup
  // starts it and sent Show when it registers. A package installed and never
  // run is started as the app that installed it was. A broker started with
  // no display of its own (by systemd, or the session bus) takes the asker's
  // for the apps it starts: the variables it does not have. Answered by
  // Opened, and the connection is then closed.
  Open = 18,
  // broker -> asker: u32 OpenStatus.
  Opened = 19,
  // broker -> app, a package's main process: string link. With none, an app
  // with no screen open starts the Activity a launcher would, as when another
  // app asks for it; with one, the Activity of the app that takes the link is
  // started with it, whatever is open. A run in the background opens a window
  // for it.
  Show = 20,
  // app -> broker: string package, u32 replacing (1: over a version there
  // was, or over the APK the package was run from; 0: a package that was not
  // there). The app installed it. Not answered: the other apps are told
  // (PackageChanged), and the broker stops the package's processes, which
  // run the code there was, the asking app's own where it replaced itself,
  // and starts the package's main process again where one ran. Only the app
  // the package's description names as its installer is heard.
  Installed = 21,
  // broker -> app: u32 PackageChange, string package, u32 the package's uid
  // (0: it has none). A package was installed, updated or removed by another
  // app: the app drops what it kept of the package and tells its receivers,
  // as Android's PACKAGE_ADDED, PACKAGE_REPLACED and PACKAGE_REMOVED do. Sent
  // to every registered process but the installer's own, which its installer
  // tells, and the package's own, which are stopped.
  PackageChanged = 22,
};
enum PackageChange : std::uint32_t {
  kPackageAdded = 0,
  kPackageReplaced = 1,
  kPackageRemoved = 2,
};
enum OpenStatus : std::uint32_t {
  kOpenShown = 0,     // the app runs: it was asked to show itself
  kOpenStarting = 1,  // the app is being started
  kOpenUnknown = 2,   // not installed, and no record of how it was run
  kOpenFailed = 3,    // it could not be started
};
enum UninstallStatus : std::uint32_t {
  kUninstalled = 0,
  kUninstallNotInstalled = 1,  // not in the package directory
  kUninstallNotInstaller = 2,  // another app installed it
  kUninstallFailed = 3,        // an install is under way, or it would not move
};
inline constexpr std::uint32_t kFound = 0;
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
// background (`a4l run --background`) and answers once it registers. The
// prefix and "<package>:<name>" is that one of the package's processes,
// started with --process=:<name>.
inline constexpr std::string_view kAppPrefix = "a4l.app:";
// A name with this prefix and an authority after it is a ContentProvider that
// other apps may use, published by the app that has it. Unlike a service's
// name, it stays that package's while the app runs: Publish of one by another
// package is refused, as Android refuses to install a second owner.
inline constexpr std::string_view kProviderPrefix = "a4l.provider:";
inline constexpr std::uint32_t kFirstUid = 10001;
inline constexpr std::uint32_t kLastUid = 19999;

// Whether `name` can be a package name the broker keeps: letters, digits,
// '.' and '_', not empty, at most kMaxName bytes.
bool valid_package(std::string_view name);
// Whether `link` can be given to an app to open: a scheme (a letter, then
// letters, digits, '+', '-' and '.'), ':' and more, with no control
// character or space, at most kMaxLink bytes. The app's own filters decide
// whether it takes it.
inline constexpr std::size_t kMaxLink = 4096;
bool valid_link(std::string_view link);
// Whether `name` is a process of a package the broker keeps: a valid package,
// or one with ':' and a name of letters, digits, '.' and '_' after it; at
// most kMaxName bytes. Sets `package` to the package part.
bool valid_process(std::string_view name, std::string_view& package);

// $XDG_RUNTIME_DIR/a4l/broker.sock, or empty if XDG_RUNTIME_DIR is not set.
std::string default_socket_path();
// $XDG_DATA_HOME/a4l/uids (or ~/.local/share/a4l/uids), or empty.
std::string default_uids_path();

// `a4l broker [--socket=PATH] [--uids=PATH] [--launch=DIR] [--packages=DIR]
// [--idle-exit=SECONDS]`: runs until SIGTERM or SIGINT, or with --idle-exit
// until no app has been connected for that long (exit 0). An idle broker
// stays while it has SMS to keep (a modem, and an app with the SMS role,
// asked once each time it goes idle); it then waits with no timer. Launch
// records go in DIR, by default "launch" beside the uid file. The account
// types' owners go in "accounts" beside it.
//
// One broker serves a socket: it holds a lock on "<socket>.lock" while it
// runs, and a socket file left by a broker that died is taken over under
// that lock only. A listening socket passed by systemd (LISTEN_FDS=1, a
// SOCK_SEQPACKET unix socket) is served in place of one the broker makes;
// its file is systemd's, and is left where it is at exit.
int run(int argc, const char* const* argv);

// The variables of a session that an app needs to reach it, which a broker
// started outside the session lacks: the names Open carries.
bool session_env_name(std::string_view name);

// Starts `a4l broker --socket=<path> --idle-exit=30` in a session of its own
// and waits until it answers, three seconds at most. For the default socket
// only, where a4l is its own session manager: `a4l open`, and `a4l run`
// with ACL_BROKER=1, start the broker that is not there. ACL_BROKER_START=0
// leaves it. The broker keeps none of the caller's descriptors; what it and
// its apps log goes to the file ACL_BROKER_LOG names, else nowhere. False
// when it is not allowed here or did not come up.
bool start_broker(const std::string& path);

// `a4l open <package> [--socket=PATH] [--notify]`: asks the broker on PATH,
// else the one $ACL_BROKER names, else the default one, to show the package's
// app. 0 when the broker shows or starts it; 1 with a line on stderr when there
// is no broker, the package is not known to it, or it cannot be started; with
// --notify, as a launcher entry has it, in a desktop notification too. On
// the default socket a broker that does not run is started (start_broker).
int open_app(int argc, const char* const* argv);

// For `a4l run`: when ACL_BROKER is set (a socket path, or "1" for the
// default one), registers `package` with the broker before the VM starts,
// sets ACL_APP_UID to the uid it gives and ACL_BROKER_FD to the connection
// for BinderLink. `apk` and `run_args` (a4l run's arguments) and this
// process's environment tell the broker how to start the app again
// (launch.h). Returns false, and changes nothing, when there is no broker to
// register with; the app then runs on its own, as without one.
// `process` is the full name of the process this run is, empty for the main
// one. `record` is whether the broker is to keep how it was started: not for
// a run with --process, which is started from another's record.
bool register_app(const std::string& package,
                  const std::string& process,
                  const std::string& apk,
                  const std::vector<std::string>& run_args,
                  bool record);

}  // namespace acl::broker

#endif  // ACL_BROKER_BROKER_H
