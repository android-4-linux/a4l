// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design (#155). No GPL-3.0 sources.
//
// How the app broker starts an app that is not running (another app binds
// one of its Services): what the app said of itself when it last registered,
// kept in a file per package. The broker runs its own a4l with it:
//
//   a4l run <apk> <args...> --background
//
// in the broker's environment, with the recorded variables over it and
// ACL_BROKER naming the broker. A record says what to run, never which
// program runs it.
#ifndef ACL_BROKER_LAUNCH_H
#define ACL_BROKER_LAUNCH_H

#include <string>
#include <string_view>
#include <vector>

namespace acl::broker {

struct Launch {
  std::string apk;                // absolute
  std::vector<std::string> args;  // a4l run's options, as launch_arg_kept
  std::vector<std::string> env;   // NAME=value, as launch_env_kept
};

inline constexpr std::size_t kMaxLaunchArgs = 64;
inline constexpr std::size_t kMaxLaunchEnv = 128;
inline constexpr std::size_t kMaxLaunchString = 16 * 1024;

// Whether an `a4l run` option goes in the record. The APK, and what does not
// fit a run in the background (a window, --split, an entry point of its own),
// do not.
bool launch_arg_kept(std::string_view arg);

// Whether an environment variable goes in the record: a4l's and Android's,
// the library path, the locale and the XDG data, cache and config homes; not
// the ones that name this run's descriptors, its uid or its broker, which
// are made new for each run, nor --split's.
bool launch_env_kept(std::string_view name);

// Whether an app the broker starts has `name` from the broker's environment
// and never from its record: what the desktop needs, the same for every app.
bool launch_env_of_session(std::string_view name);

// Makes the record of one app the way to start another that has none: a
// package installed and never run is started as the app that asks for it, or
// the app that installed it, was. What was that app's own is taken out: of
// the options, all but the ones that name the runtime and how APKs are
// checked (--runtime, --vm, --framework, --verify), so not its signer pin,
// its surface id, its class path or its cache; of the variables, all but the
// ones launch_env_inherited names.
void inherit_launch(Launch* l);

// Whether a variable of one app's record goes to an app that is started from
// it: what describes the runtime and the session does. ACL_ALLOW_DEVICES
// does not: a permission given by hand is that app's alone.
bool launch_env_inherited(std::string_view name);

// The sound settings of `session` (NAME=value, the broker's environment) in
// place of the record's, all of them together, where the session names a
// sound output (ACL_AUDIO). An app installed by one that ran silent is not
// silent for that.
void session_sound(const std::vector<std::string>& session, Launch* l);

// The same for an app's own record, where that names no sound output: one
// made before the session had one. An output it does name stays.
void recorded_sound(const std::vector<std::string>& session, Launch* l);

// The variables part of that alone, for a record of the package's own that is
// used with another of its APKs: an installed version, with its own splits.
void without_own_env(Launch* l);

// The WebView the run was given in place of the installed one it chose, for a
// record: the next start chooses again, and ACL_WEBVIEW=builtin has the given
// one to keep to. `given` is null where the run did not choose; empty where it
// was given none.
void keep_given_webview(const char* given, Launch* l);

// Adds glibc.pthread.rseq=0 to GLIBC_TUNABLES in `env` (NAME=value), unless it
// sets that one itself. glibc registers rseq(2) on each thread it starts, and
// the seccomp filter an Android app puts on its own process need not allow
// that: bionic does not use it. Chrome's ends the process.
void without_rseq(std::vector<std::string>* env);

// Whether a record can be written and run: an absolute APK path, and within
// the bounds above, with no line break or NUL anywhere and every variable
// one launch_env_kept takes.
bool valid_launch(const Launch& l);

// The records, one file per package in `dir`: "apk <path>", "arg <option>"
// and "env <NAME=value>" lines.
class LaunchRecords {
 public:
  explicit LaunchRecords(std::string dir) : dir_(std::move(dir)) {}

  // Replaces the package's record. The directory is made 0700 (its parents
  // as the umask has it), the file 0600, and written whole or not at all.
  bool save(const std::string& package, const Launch& l) const;
  // False when there is none, or it does not parse or is not valid.
  bool load(const std::string& package, Launch& out) const;
  // Deletes the package's record, if it has one.
  void remove(const std::string& package) const;

 private:
  std::string dir_;
};

}  // namespace acl::broker

#endif  // ACL_BROKER_LAUNCH_H
