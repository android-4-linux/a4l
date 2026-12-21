// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design (ADR-0009 Decision 2, C4); bubblewrap's
// documented command line (bwrap(1)), user_namespaces(7), mount_namespaces(7).
// No GPL-3.0 sources.
//
// Confinement of the --split app process. The broker does not start the app
// process directly: it starts bubblewrap, which builds a user, mount, pid,
// ipc, uts and (by default) network namespace holding a read-only view of
// the host's /usr, the inputs a4l itself needs, one GPU render node and the
// app's own two directories, and then executes a4l inside it. The app process
// installs its seccomp filter itself (confine/seccomp_filter.h) before any
// byte of the APK runs.
//
// This header is the plan: which host paths the child may see, and the
// bubblewrap command line that says so. Building it reads the host filesystem
// and executes nothing.
#ifndef ACL_CONFINE_CONFINE_H
#define ACL_CONFINE_CONFINE_H

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <spawn.h>

namespace acl::confine {

// What the child sees. Every path is absolute and appears in the sandbox at
// the path it has on the host, so nothing a4l was told by path needs
// translating.
struct Plan {
  std::string bwrap;  // the bubblewrap executable
  // Read-only. Files or directories.
  std::vector<std::string> ro;
  // Read-only, skipped if absent on the host.
  std::vector<std::string> ro_optional;
  // Writable directories: the app's data and cache, nothing else.
  std::vector<std::string> rw;
  // {host directory, path in the sandbox}: writable, at a path of Android's.
  // The one exception to "at the path it has on the host": an app that
  // builds /data/data/<package> from a literal finds its data directory
  // there, as on Android.
  std::vector<std::pair<std::string, std::string>> rw_at;
  // Character devices passed through: GPU render nodes, and the nodes of
  // hardware video decoders.
  std::vector<std::string> devices;
  // {target, link}: links recreated in the sandbox (/lib64 -> usr/lib64).
  std::vector<std::pair<std::string, std::string>> symlinks;
  bool share_net = false;      // keep the host's network namespace
  bool disable_userns = true;  // bubblewrap >= 0.8: no nested user namespace
  std::uint64_t tmp_bytes = 256ull << 20;  // size cap of the private /tmp
};

// The bubblewrap command line for `plan`, ending in "--"; the program to run
// and its arguments follow. Pure: reads nothing.
std::vector<std::string> bwrap_argv(const Plan& plan);

// What the caller knows that the plan cannot find out by itself.
struct Inputs {
  std::string apk;                    // the admitted APK
  std::string package_dir;            // pkg::safe_package_dir() of the app
  std::vector<std::string> ro_paths;  // --framework, --classpath, ...
  std::vector<std::string> rw_paths;  // --cache
  bool share_net = false;
};

// Result of planning: the plan, and the environment the child gets.
struct Launch {
  Plan plan;
  std::vector<std::string> env;  // "NAME=value", complete
  std::string data_dir;          // the app's writable data directory
  std::string cache_dir;         // and its cache directory
};

// Build the plan for this host and this process's environment. Creates the
// app's data and cache directories (0700) if missing. Returns false and fills
// `error` if confinement cannot be set up: no bubblewrap, no user namespaces,
// or an input that would expose the home or runtime directory.
bool plan_launch(const Inputs& in,
                 char** environment,
                 Launch& out,
                 std::string& error);

// Close every descriptor from `first` up in the spawned child. glibc 2.34 has
// an action for it. Before that the open descriptors are listed here and each
// gets a close action; one opened without O_CLOEXEC by another thread between
// the listing and the spawn is inherited. Closing one that is already gone
// (the listing's own) is not an error to posix_spawn.
void spawn_close_from(posix_spawn_file_actions_t* fa, int first);

// Set up `attr` for posix_spawn so that the child starts with no signal
// blocked, as a program expects. a4l blocks SIGTERM and SIGINT in every
// thread but one (log/shutdown.h), and a child would otherwise start with the
// mask of the thread that made it. The caller destroys `attr`. False when it
// could not be set up; `attr` is then destroyed, and the caller spawns
// without it.
bool spawn_unblocked(posix_spawnattr_t* attr);

// Run `program` inside the sandbox of `plan` with `env` as its environment,
// no standard streams and no system call filter, and wait for it. For a4l's
// own helpers, which prepare something the app process then only reads; never
// for code from an APK. Returns its exit status, or -1 if it could not be
// started, ended by a signal or was still running after `timeout_ms` (it is
// then killed).
int run_in_sandbox(const Plan& plan,
                   const std::vector<std::string>& program,
                   const std::vector<std::string>& env,
                   int timeout_ms);

// --- pieces, exposed for tests -------------------------------------------

// Lexically normalized absolute path ("" if `p` is not absolute): no ".",
// "..", repeated or trailing slashes. Does not touch the filesystem.
std::string normalize(std::string_view p);

// True if `ancestor` is `path` or a directory above it. Both normalized.
bool is_same_or_ancestor(std::string_view ancestor, std::string_view path);

// Why `path` must not be bound into the sandbox, or "" if it may be: it is
// the root, a top-level directory that is not a system one, or it contains
// one of `protected_dirs` (the home directory, the runtime directory).
std::string refuse_reason(std::string_view path,
                          const std::vector<std::string>& protected_dirs);

// True if the child is given this environment variable. The child's
// environment is an allowlist: a4l's own variables, the loader's, locale,
// GPU driver selection, sanitizer options. Session variables (D-Bus, the
// display, agent sockets) and anything unknown are not passed.
bool env_is_passed(std::string_view name);

// The a4l environment variables whose value is a path, or a colon-separated
// list of paths, that the child reads.
const std::vector<std::string_view>& path_variables();

// What a V4L2 node says of itself (VIDIOC_QUERYCAP, VIDIOC_ENUM_FMT on its
// input queue).
struct VideoNodeFacts {
  bool m2m = false;  // an input and an output queue: no sensor, no tuner
  bool coded_input = false;   // takes a compressed format
  bool raw_input = false;     // takes a raw one: an encoder, a scaler
  bool coded_output = false;  // gives a compressed one: an encoder
};

// True if the node is a video decoder and nothing else: compressed data in,
// pictures out. A camera, an encoder and a converter are not, and the app
// process is not given them.
bool is_video_decoder(const VideoNodeFacts& facts);

// Sort, drop duplicates and drop paths already covered by an ancestor in the
// list. Bubblewrap applies binds in order, so a parent must precede a child.
std::vector<std::string> minimal_cover(std::vector<std::string> paths);

}  // namespace acl::confine

#endif  // ACL_CONFINE_CONFINE_H
