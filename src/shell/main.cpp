// SPDX-License-Identifier: Apache-2.0
// Provenance: specs/shell.md (pending), Android SDK launch semantics,
// xdg-desktop specs. No GPL-3.0 sources.
//
// a4l CLI. `a4l run <app.apk>` drives the Phase 1 runtime-spine vertical:
// open the APK (pkg), inspect its DEX/ABIs, configure a VM, and invoke a static
// main() through the runtime seam. The ART/JVM backends report Unavailable
// until they land (R-1 / ADR-0001); `--vm=null` exercises the full plumbing
// today.

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <spawn.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>  // getpid, for a per-process DEX conversion work dir

#include "acl_config.h"
#include "audio/audio.h"
#include "broker/broker.h"
#include "broker/installed.h"
#include "broker/refresh.h"
#include "confine/confine.h"
#include "confine/seccomp_filter.h"
#include "dex/dex_to_jvm.h"
#include "dex/dexfile.h"
#include "log/log.h"
#include "log/shutdown.h"
#include "media/gst_codec.h"
#include "pkg/apk.h"
#include "pkg/apk_stage.h"
#include "pkg/apk_verify.h"
#include "pkg/art_profile.h"
#include "pkg/manifest.h"
#include "runtime/gpu_options.h"
#include "runtime/jni_stamp.h"
#include "runtime/runtime_dir.h"
#include "runtime/system_root.h"
#include "runtime/time_zone.h"
#include "runtime/vm.h"
#include "svc/modem/call_keeper.h"
#include "wm/present.h"
#include "wm/split_present.h"

extern char** environ;

// The directory --runtime (or ACL_RUNTIME) named, for the app broker's launch
// record: use_runtime_dir takes the option out of the arguments.
static std::string g_runtime_dir;
// The bytes main's arguments are in, which /proc/self/cmdline shows.
static char* g_args_begin = nullptr;
static std::size_t g_args_size = 0;

// Make /proc/self/cmdline the app's process name alone, as Android does. Native
// code has no other way to ask which of the app's processes it is in: Firefox's
// media process ends where it does not find ":media" there. Nothing reads the
// arguments after this: main has them as strings. A name that does not fit is
// left out, since part of one could be another process's.
static void show_process_name(const std::string& name) {
  if (g_args_begin == nullptr || name.empty() || name.size() >= g_args_size)
    return;
  std::memset(g_args_begin, 0, g_args_size);
  std::memcpy(g_args_begin, name.data(), name.size());
}

namespace {

constexpr std::string_view kTag = "acl";

// Exit codes.
enum : int {
  kOk = 0,
  kUsage = 1,
  kBackendUnavailable = 2,
  kRuntimeError = 3,
  kNoProfile = 4,   // a4l profile: the APK carries no baseline profile
  kNoCompiler = 5,  // a4l dexopt: the runtime has no dex2oat or boot image
};

void print_version() {
  std::printf("a4l %s\n", ACL_VERSION);
}

void print_roster() {
  // Phase 0 smoke: prove the native-core module link graph resolves.
  namespace r = acl::runtime;
  std::printf("profile: %s\n", ACL_PROFILE_AUTOMOTIVE ? "automotive" : "phone");
  std::printf(
      "runtime backends: art (target), jvm (fallback), null (plumbing)\n");
  (void)r::backend_name(r::Backend::Art);
}

void print_usage() {
  std::printf(
      "usage: a4l <command> [options]\n"
      "\n"
      "commands:\n"
      "  run <app.apk|package>\n"
      "                       inspect and launch an APK, or by its package "
      "name an\n"
      "                       app installed in the package directory; "
      "--runtime=<dir> "
      "(or\n"
      "                       $ACL_RUNTIME) takes ART, the framework and the "
      "rest\n"
      "                       from a directory tools/stage-runtime.sh made\n"
      "  open <package> [--view=<link>] [--socket=<path>] [--notify]\n"
      "                       ask the broker to show the package's app: "
      "started if\n"
      "                       it does not run, as the desktop entry of an "
      "installed\n"
      "                       app does; --view=<link> has it open the "
      "link, as a\n"
      "                       browser hands one to the app that claims it\n"
      "  dex <file>           dump classes/methods of a .dex or .apk\n"
      "  verify <app.apk>     check the APK's v2/v3 signature and print its "
      "signer\n"
      "                       certificate digest; exit 0 only if it verifies\n"
      "  profile <app.apk> <out.prof> [--location=<path>]\n"
      "                       write the APK's baseline profile as the ART app "
      "profile\n"
      "                       dex2oat reads (speed-profile); --location is the "
      "path\n"
      "                       the app runs from, if not the APK's; exit 4 if "
      "the APK\n"
      "                       has no profile\n"
      "  refresh [--packages=DIR]\n"
      "                       compile the installed apps for the runtime of "
      "$ACL_RUNTIME,\n"
      "                       where they are not yet, and repair their "
      "launcher\n"
      "                       entries; waits while the device is on battery. "
      "The\n"
      "                       session's broker starts it (ACL_REFRESH=0: "
      "not)\n"
      "  dexopt <app.apk> [--dm=<file>] [--filter=speed-profile|speed]\n"
      "                       compile the app's code with the runtime's "
      "dex2oat, to\n"
      "                       oat/ beside the APK; the profile is the .dm "
      "file's or\n"
      "                       the APK's own; exit 4 with no profile, 5 with "
      "no\n"
      "                       compiler\n"
      "  tone [options]       play a test tone through the audio backend "
      "(manual\n"
      "                       audio check); streams to PipeWire, else silent "
      "null sink\n"
      "  check-runtime <lib>...\n"
      "                       read the source stamp of libacl_graphics_jni.so "
      "and\n"
      "                       libacl_gles_jni.so files (they are not loaded) "
      "and\n"
      "                       compare with this a4l's; exit 0 only if all "
      "match\n"
      "  broker [--socket=<path>] [--uids=<path>] [--launch=<dir>]\n"
      "         [--packages=<dir>] [--idle-exit=<seconds>]\n"
      "                       run the app broker: apps run with ACL_BROKER "
      "set\n"
      "                       get a uid each and can call each other's "
      "services;\n"
      "                       one that has run before is started for "
      "another's\n"
      "                       bindService; a package in the package "
      "directory\n"
      "                       is installed to them\n"
      "                       one broker serves a socket; with --idle-exit "
      "it\n"
      "                       leaves when no app has been connected that "
      "long.\n"
      "                       `a4l open` and `a4l run` with ACL_BROKER=1 "
      "start\n"
      "                       it on the default socket when none runs\n"
      "  (no command)         print version and build profile\n"
      "\n"
      "run options:\n"
      "  --vm=<art|jvm|null>  runtime backend (default: $ACL_VM or art)\n"
      "  --main=<class>       static main() class to invoke\n"
      "  --service=<class>    host a MediaBrowserService (automotive media "
      "path);\n"
      "                       with --present, in a window that browses and "
      "plays it\n"
      "  --cal=<class>        host a CarAppService (automotive Car App Library "
      "path)\n"
      "  --classpath=<paths>  extra classpath entries (colon-separated); the "
      "JVM\n"
      "                       backend runs .class/.jar from here (DEX is not "
      "loaded\n"
      "                       by a stock JVM)\n"
      "  --convert-dex        convert the APK's DEX to JVM classes and add "
      "them to\n"
      "                       the classpath (implied by --vm=jvm)\n"
      "  --framework=<paths>  vendored android.* framework boot classpath "
      "(colon-\n"
      "                       separated); also read from $ACL_FRAMEWORK\n"
      "  --cache=<dir>        DEX->OAT / dalvik-cache directory\n"
      "  --ivi-surface-id=<n> on an ivi-shell compositor: take the window "
      "role as\n"
      "                       ivi surface <n> (--present; also "
      "$ACL_WL_SHELL=ivi\n"
      "                       with $ACL_IVI_SURFACE_ID)\n"
      "  --verify=<mode>      APK signature policy (default: $ACL_APK_VERIFY "
      "or warn)\n"
      "                       warn: refuse a signature that fails, run an "
      "unsigned APK\n"
      "                       require: run only an APK whose signature "
      "verifies\n"
      "                       off: check nothing\n"
      "  --signer=<sha256>    run only an APK signed by this certificate "
      "(comma-\n"
      "                       separated list; also $ACL_APK_SIGNER); implies "
      "require\n"
      "  --split              run the app in a confined child process; this "
      "one keeps\n"
      "                       the display, input and APK verification (GPU "
      "present\n"
      "                       only). The child is sandboxed with bubblewrap "
      "and a\n"
      "                       seccomp filter: no home directory, no session, "
      "no\n"
      "                       network. $ACL_SPLIT_RO adds read-only paths\n"
      "  --split=unconfined   the same split with nothing confining the "
      "child\n"
      "  --net=host           with --split: share the host's network (and "
      "with it\n"
      "                       every local service and abstract socket)\n"
      "  --present            show the rendered content view in a Wayland "
      "window\n"
      "                       (wcs); no-op if no compositor / built without "
      "wcs\n"
      "  --present-frames=<n> present continuously for n frames via a "
      "Choreographer\n"
      "                       loop (implies --present; 0 = until the window "
      "closes)\n"
      "  --background         run with no Activity and no window, for other "
      "apps'\n"
      "                       bindings to its Services; ends when it has had "
      "no\n"
      "                       Binder link for a while (the app broker starts "
      "apps so)\n"
      "  --process=<name>     run as the app's process <name> (\":conf\" for "
      "<package>:conf):\n"
      "                       makes only the providers the manifest puts in "
      "it\n"
      "\n"
      "tone options:\n"
      "  --freq=<hz>          tone frequency (default 440)\n"
      "  --seconds=<s>        duration (default 2)\n"
      "  --rate=<hz>          sample rate (default 48000)\n"
      "  --channels=<n>       channel count (default 2)\n"
      "  --amplitude=<0..1>   volume, fraction of full scale (default 0.6)\n"
      "\n"
      "  -h, --help           show this help\n"
      "  -v, --version        show version\n");
}

// Split "--key=value"; returns true and fills value when arg starts with key.
bool match_opt(std::string_view arg, std::string_view key, std::string& value) {
  if (arg.substr(0, key.size()) == key && arg.size() > key.size() &&
      arg[key.size()] == '=') {
    value = std::string(arg.substr(key.size() + 1));
    return true;
  }
  return false;
}

// Whether the app's processes are to run apart: ACL_PROCESSES=split, with an
// app broker to find them by (HostBootstrap.splitProcesses).
bool processes_apart() {
  const char* mode = std::getenv("ACL_PROCESSES");
  const char* broker = std::getenv("ACL_BROKER");
  return mode != nullptr && std::string_view(mode) == "split" &&
         broker != nullptr && *broker != '\0';
}

// An --process value: ":name", or a full process name; letters, digits, '.',
// '_' and ':' (after the first ':' of a private one), at most 255 bytes.
bool valid_process_arg(std::string_view v) {
  if (v.empty() || v.size() > 255 || v == ":")
    return false;
  for (char c : v) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '.' || c == '_' || c == ':';
    if (!ok)
      return false;
  }
  return true;
}

// Android ends an app by killing its process (Runtime.halt / SIGKILL), never by
// tearing down the ART VM. A graceful DestroyJavaVM (vm->shutdown()) — or a
// normal exit() running atexit / static dtors — races the still-live in-process
// native threads (Chromium's ThreadPool): as the VM/process winds down they
// call AttachCurrentThread, which returns JNI_ERR, and Chromium's
// CHECK_EQ(JNI_OK) aborts (base/android/jni_android.cc) -> SIGTRAP, which ART's
// fault handler then reenters ("HandleUnexpected Signal reentered") and HANGS.
// So end a run the Android way: skip the VM teardown and hard-exit the process
// (the OS reclaims everything), both on normal completion (end_run) and on a
// termination signal (shutdown::end_on_signals, once the app is running).
// The devices the process holds are closed first, by a4l and not by the
// kernel under threads that are being killed: see log/shutdown.h.
[[noreturn]] void end_run(int code) {
  acl::shutdown::exit_now(code);  // flushes app stdout/stderr on the way
}

// Split a comma-separated list of certificate digests into `out`. Returns
// false, naming the bad one, if any is not a SHA-256 digest: a pin that can
// never match must not look like a pin that did not match.
bool split_signers(std::string_view v,
                   std::vector<std::string>& out,
                   std::string& bad) {
  while (!v.empty()) {
    const std::size_t comma = v.find(',');
    const std::string_view one = v.substr(0, comma);
    if (!one.empty()) {
      if (!acl::pkg::valid_cert_digest(one)) {
        bad = std::string(one);
        return false;
      }
      out.emplace_back(one);
    }
    if (comma == std::string_view::npos)
      break;
    v.remove_prefix(comma + 1);
  }
  return true;
}

// Log what a signature check found and decide whether the APK may run.
bool report_and_admit(const acl::pkg::SigResult& sig,
                      const acl::pkg::VerifyPolicy& policy,
                      long long ms) {
  namespace pkg = acl::pkg;
  const bool admit = pkg::admits(policy, sig);
  if (sig.verified()) {
    for (const pkg::ApkSigner& s : sig.signers) {
      acl::log::i(kTag, "signature: verified {} in {} ms, signer sha256={}",
                  pkg::sig_scheme_name(sig.scheme), ms, s.cert_sha256);
    }
    if (!admit) {
      acl::log::e(kTag,
                  "signature: signer is not one of the {} pinned "
                  "certificate(s); refusing to run",
                  policy.signers.size());
    }
    return admit;
  }
  if (!admit) {
    acl::log::e(kTag, "signature: {} ({}); refusing to run",
                pkg::sig_status_name(sig.status), sig.message);
    return false;
  }
  acl::log::w(kTag, "signature: {} ({}); running it anyway (--verify=warn)",
              pkg::sig_status_name(sig.status), sig.message);
  return true;
}

long long ms_since(std::chrono::steady_clock::time_point t0) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now() - t0)
      .count();
}

// True if the policy needs a signature to hold, as opposed to reporting on it.
bool enforces(const acl::pkg::VerifyPolicy& policy) {
  return policy.mode == acl::pkg::VerifyMode::Require ||
         !policy.signers.empty();
}

// Check `apk` in place and decide whether it may run. This is the reporting
// path (--verify=warn or off): the verdict describes the file as it was read
// here, and the runtime reads the same path again later.
bool admit_in_place(const acl::pkg::Apk& apk,
                    const acl::pkg::VerifyPolicy& policy,
                    acl::pkg::SigResult& sig) {
  if (policy.mode == acl::pkg::VerifyMode::Off) {
    acl::log::w(kTag, "signature: not checked (--verify=off)");
    return true;
  }
  const auto t0 = std::chrono::steady_clock::now();
  sig = acl::pkg::verify_signature(apk);
  return report_and_admit(sig, policy, ms_since(t0));
}

// The enforcing path (--verify=require or a pinned --signer): copy the APK
// into a4l's private cache, verify the copy, and replace `apk` and `apk_path`
// with the copy, so that everything the runtime reads afterwards is what was
// verified (ADR-0009 C1). Fills `lib_dir` with where its native libraries go.
bool admit_verified_copy(std::optional<acl::pkg::Apk>& apk,
                         std::string& apk_path,
                         const acl::pkg::VerifyPolicy& policy,
                         std::string& lib_dir,
                         acl::pkg::SigResult& sig) {
  namespace pkg = acl::pkg;
  std::string error;
  const std::string root = pkg::private_cache_root(error);
  if (root.empty()) {
    acl::log::e(kTag,
                "signature: no private cache to verify into ({}); "
                "refusing to run",
                error);
    return false;
  }
  const auto t0 = std::chrono::steady_clock::now();
  pkg::StageResult res = pkg::stage_verified(*apk, root);
  if (!res.error.empty()) {
    acl::log::e(kTag, "signature: {}; refusing to run", res.error);
    return false;
  }
  if (!report_and_admit(res.sig, policy, ms_since(t0)))
    return false;
  if (!res.staged) {  // admitted but not staged: the policy would be hollow
    acl::log::e(kTag, "signature: no verified copy was made; refusing to run");
    return false;
  }
  apk_path = res.staged->dir + "/base.apk";
  lib_dir = res.staged->lib_dir;
  acl::log::i(kTag, "signature: running the verified copy {} ({})", apk_path,
              res.staged->reused ? "reused" : "copied");
  // res.staged->lock_fd stays open on purpose: it marks the copy as in use
  // until this process exits.
  apk = std::move(res.staged->apk);
  sig = std::move(res.sig);
  return true;
}

// Whether `split` belongs to the app whose base APK has `base` as its manifest:
// the same package and version, as Android asks of one it installs.
bool split_of(const acl::pkg::Apk& split,
              const acl::pkg::Manifest& base,
              acl::pkg::Manifest& manifest,
              std::string& why) {
  acl::pkg::ZipError zerr;
  const auto bytes = split.read("AndroidManifest.xml", zerr);
  if (!bytes || !acl::pkg::parse_manifest(*bytes, manifest).is_ok()) {
    why = "it has no manifest that parses";
    return false;
  }
  if (manifest.package != base.package ||
      manifest.version_code != base.version_code) {
    why = "it is of another package or version";
    return false;
  }
  return true;
}

// The name PackageManager lists a split under: the manifest's, or the file's
// (split_config.en.apk is "config.en") where that has none or one that could
// not be told from its neighbors in a ':'-separated list.
std::string split_name(const acl::pkg::Manifest& manifest,
                       const std::string& path) {
  if (!manifest.split.empty() && manifest.split.find(':') == std::string::npos)
    return manifest.split;
  std::string name = std::filesystem::path(path).stem().string();
  if (name.rfind("split_", 0) == 0)
    name.erase(0, 6);
  return name;
}

// One of the app's splits, as admitted.
struct Split {
  std::string path;
  acl::pkg::Manifest manifest;
  bool has_code = false;  // a classes.dex: a feature split's
};

// The splits installed with the app, from ACL_SPLIT_APKS, held to what the
// base APK was: the same policy, and the base's package, version and signers.
// Their libraries and resources are the app's, so a signature that has to hold
// for the base has to hold for them. The variable then lists those admitted,
// the verified copies with an enforcing policy, and ACL_SPLIT_NAMES their
// names, in the same order. One that does not belong is left out, or refuses
// the run where the policy enforces.
bool admit_splits(const acl::pkg::Apk& base,
                  const acl::pkg::SigResult& base_sig,
                  const acl::pkg::VerifyPolicy& policy,
                  std::vector<Split>& admitted) {
  const char* list = std::getenv("ACL_SPLIT_APKS");
  if (list == nullptr || *list == '\0')
    return true;
  acl::pkg::Manifest base_manifest;
  acl::pkg::ZipError zerr;
  if (const auto bytes = base.read("AndroidManifest.xml", zerr))
    (void)acl::pkg::parse_manifest(*bytes, base_manifest);
  const bool enforced = enforces(policy);
  std::string names;
  // A copy: setenv below may free what getenv returned.
  const std::string paths(list);
  std::string_view rest = paths;
  while (!rest.empty()) {
    const std::size_t colon = rest.find(':');
    std::string path(rest.substr(0, colon));
    rest = colon == std::string_view::npos ? std::string_view{}
                                           : rest.substr(colon + 1);
    if (path.empty())
      continue;
    const std::string given = path;
    acl::pkg::Manifest manifest;
    std::string why;
    std::optional<acl::pkg::Apk> apk = acl::pkg::Apk::open(path, zerr);
    if (!apk) {
      why = zerr.message;
    } else {
      acl::pkg::SigResult sig;
      std::string lib_dir;  // its libraries go where the base's do
      if (enforced ? !admit_verified_copy(apk, path, policy, lib_dir, sig)
                   : !admit_in_place(*apk, policy, sig)) {
        acl::log::e(kTag, "split {}: not admitted", given);
        return false;
      }
      if (split_of(*apk, base_manifest, manifest, why) && base_sig.verified() &&
          !same_signers(base_sig, sig))
        why = "the base APK's signer did not sign it";
    }
    if (why.empty() && enforced && path.find(':') != std::string::npos)
      why = "the path of its verified copy has a ':'";
    if (!why.empty()) {
      if (enforced) {
        acl::log::e(kTag, "split {}: {}; refusing to run", given, why);
        return false;
      }
      acl::log::w(kTag, "split {}: {}; left out", given, why);
      continue;
    }
    if (!admitted.empty())
      names += ':';
    names += split_name(manifest, given);
    const bool has_code = apk->find("classes.dex") != nullptr;
    admitted.push_back(
        {std::filesystem::absolute(path).lexically_normal().string(),
         std::move(manifest), has_code});
  }
  std::string joined;
  for (const Split& s : admitted)
    joined += (joined.empty() ? "" : ":") + s.path;
  ::setenv("ACL_SPLIT_APKS", joined.c_str(), 1);
  ::setenv("ACL_SPLIT_NAMES", names.c_str(), 1);
  return true;
}

int cmd_profile(const std::vector<std::string>& args) {
  std::string apk_path, out_path, location;
  for (const std::string& a : args) {
    std::string v;
    if (match_opt(a, "--location", v)) {
      location = v;
    } else if (!a.empty() && a[0] == '-') {
      std::fprintf(stderr, "profile: unknown option '%s'\n", a.c_str());
      return kUsage;
    } else if (apk_path.empty()) {
      apk_path = a;
    } else if (out_path.empty()) {
      out_path = a;
    } else {
      std::fprintf(stderr, "profile: unexpected argument '%s'\n", a.c_str());
      return kUsage;
    }
  }
  if (apk_path.empty() || out_path.empty()) {
    std::fprintf(stderr, "profile: expected <app.apk> <out.prof>\n");
    return kUsage;
  }
  if (location.empty())
    location = apk_path;
  acl::pkg::ZipError zerr;
  auto apk = acl::pkg::Apk::open(apk_path, zerr);
  if (!apk.has_value()) {
    std::fprintf(stderr, "profile: cannot open %s: %s\n", apk_path.c_str(),
                 zerr.message.c_str());
    return kRuntimeError;
  }
  std::string error;
  auto prof = acl::pkg::art_profile_from_apk(*apk, location, error);
  if (!prof.has_value()) {
    if (error.empty()) {
      std::fprintf(stderr, "profile: %s has no baseline profile\n",
                   apk_path.c_str());
      return kNoProfile;
    }
    std::fprintf(stderr, "profile: %s: %s\n", apk_path.c_str(), error.c_str());
    return kRuntimeError;
  }
  std::ofstream out(out_path, std::ios::binary | std::ios::trunc);
  out.write(reinterpret_cast<const char*>(prof->bytes.data()),
            static_cast<std::streamsize>(prof->bytes.size()));
  out.close();
  if (!out) {
    std::fprintf(stderr, "profile: cannot write %s\n", out_path.c_str());
    std::remove(out_path.c_str());
    return kRuntimeError;
  }
  std::fprintf(stderr,
               "profile: %zu classes, %zu methods in %zu dex files "
               "(%zu entries for other dex files left out)\n",
               prof->classes, prof->methods, prof->dex_files, prof->skipped);
  return kOk;
}

// a4l dexopt: compile an app's own code ahead of time with the runtime's
// dex2oat, to where ART looks for it: oat/<isa>/<name>.odex beside the APK,
// whose directory has to be writable. The runtime is the one this process was
// started with (ACL_ART_HOME, ACL_ART_BOOT_IMAGE, ACL_ART_HOST_BOOTSTRAP), so
// what is compiled matches the boot image the app will run on. ART checks what
// it finds against the APK and that image, and ignores it when either changed.
int cmd_dexopt(const std::vector<std::string>& args) {
  namespace fs = std::filesystem;
  std::string apk_path, dm_path, filter = "speed-profile";
  for (const std::string& a : args) {
    std::string v;
    if (match_opt(a, "--dm", v)) {
      dm_path = v;
    } else if (match_opt(a, "--filter", v)) {
      filter = v;
    } else if (!a.empty() && a[0] == '-') {
      std::fprintf(stderr, "dexopt: unknown option '%s'\n", a.c_str());
      return kUsage;
    } else if (apk_path.empty()) {
      apk_path = a;
    } else {
      std::fprintf(stderr, "dexopt: unexpected argument '%s'\n", a.c_str());
      return kUsage;
    }
  }
  if (apk_path.empty() || (filter != "speed-profile" && filter != "speed")) {
    std::fprintf(stderr,
                 "dexopt: expected <app.apk> [--dm=<file>] "
                 "[--filter=speed-profile|speed]\n");
    return kUsage;
  }
  // The path is ART's name for the app's code and is compared as text; ':'
  // separates paths in the lists dex2oat takes.
  const fs::path apk_file(apk_path);
  if (!apk_file.is_absolute() || apk_path.find(':') != std::string::npos ||
      apk_file.lexically_normal() != apk_file || !apk_file.has_extension()) {
    std::fprintf(stderr, "dexopt: %s: not a plain absolute path to an APK\n",
                 apk_path.c_str());
    return kUsage;
  }
  const auto env = [](const char* name) {
    const char* v = std::getenv(name);
    return std::string(v != nullptr ? v : "");
  };
  const std::string home = env("ACL_ART_HOME");
  const std::string image = env("ACL_ART_BOOT_IMAGE");
  const std::string hostboot = env("ACL_ART_HOST_BOOTSTRAP");
  const std::string framework = env("ACL_ART_FRAMEWORK");
#if defined(__aarch64__)
  const std::string isa = "arm64";
#else
  const std::string isa = "x86_64";
#endif
  const std::string dex2oat = home + "/bin/dex2oat64";
  if (home.empty() || ::access(dex2oat.c_str(), X_OK) != 0) {
    std::fprintf(stderr,
                 "dexopt: not compiled: the runtime has no dex2oat64\n");
    return kNoCompiler;
  }
  std::string bcp;
  if (!image.empty()) {
    std::ifstream in(fs::path(image).parent_path() / isa / "boot.bcp");
    std::getline(in, bcp);
  }
  if (bcp.empty() || hostboot.empty()) {
    std::fprintf(stderr,
                 "dexopt: not compiled: no boot image with its boot.bcp\n");
    return kNoCompiler;
  }

  const fs::path dir = apk_file.parent_path() / "oat" / isa;
  std::error_code ec;
  // One level at a time, so the APK's own directory is never made: a version
  // an update removed while this waited to run must not come back empty.
  fs::create_directory(dir.parent_path(), ec);
  if (!ec)
    fs::create_directory(dir, ec);
  if (ec || ::access(dir.c_str(), W_OK) != 0) {
    std::fprintf(stderr, "dexopt: not compiled: cannot write %s\n",
                 dir.c_str());
    return kRuntimeError;
  }
  const std::string stem = apk_file.stem().string();
  const std::string tmp =
      (dir / ("." + stem + "." + std::to_string(::getpid()))).string();
  const std::string log = (dir / (stem + ".dexopt.log")).string();
  const auto clean = [&] {
    for (const char* ext : {".odex", ".vdex", ".prof"})
      std::remove((tmp + ext).c_str());
  };

  // Which runtime this was tried for, whatever comes of it: `a4l refresh` does
  // not try an app again on the same one.
  const auto note = [&] {
    const std::string key = acl::broker::runtime_key(image, hostboot, isa);
    if (!key.empty())
      acl::broker::write_code_note((dir / (stem + ".key")).string(),
                                   {key, filter});
  };

  // The profile: the one that came with the APK (a .dm file, already in the
  // form ART reads) or else the baseline profile inside the APK.
  std::vector<std::string> argv = {dex2oat};
  if (filter == "speed-profile") {
    std::vector<std::uint8_t> bytes;
    acl::pkg::ZipError zerr;
    if (!dm_path.empty()) {
      if (auto dm = acl::pkg::Apk::open(dm_path, zerr); dm.has_value()) {
        if (auto got = dm->read("primary.prof", zerr); got.has_value())
          bytes = std::move(*got);
      }
    }
    // ART's limit for an app profile.
    constexpr std::size_t kMaxProfile = 1'500'000;
    if (bytes.size() < 8 || bytes.size() > kMaxProfile ||
        std::memcmp(bytes.data(),
                    "pro\0"
                    "015\0",
                    8) != 0) {
      bytes.clear();
      auto apk = acl::pkg::Apk::open(apk_path, zerr);
      if (!apk.has_value()) {
        std::fprintf(stderr, "dexopt: cannot open %s: %s\n", apk_path.c_str(),
                     zerr.message.c_str());
        return kRuntimeError;
      }
      std::string error;
      if (auto prof = acl::pkg::art_profile_from_apk(*apk, apk_path, error);
          prof.has_value()) {
        bytes = std::move(prof->bytes);
      } else if (!error.empty()) {
        std::fprintf(stderr, "dexopt: %s: %s\n", apk_path.c_str(),
                     error.c_str());
        return kRuntimeError;
      }
    }
    if (bytes.empty()) {
      std::fprintf(stderr, "dexopt: not compiled: %s has no profile\n",
                   apk_path.c_str());
      note();
      return kNoProfile;
    }
    std::ofstream out(tmp + ".prof", std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    out.close();
    if (!out) {
      std::fprintf(stderr, "dexopt: cannot write %s.prof\n", tmp.c_str());
      clean();
      return kRuntimeError;
    }
    argv.push_back("--profile-file=" + tmp + ".prof");
  }
  // Half the processors: an install is not what the user is waiting for.
  const unsigned cores = std::max(1u, std::thread::hardware_concurrency() / 2);
  argv.insert(argv.end(),
              {"--instruction-set=" + isa, "--instruction-set-features=default",
               "--compiler-filter=" + filter, "--boot-image=" + image,
               "--runtime-arg", "-Xbootclasspath:" + bcp, "--runtime-arg",
               "-Xbootclasspath-locations:" + bcp,
               "--class-loader-context=PCL[" +
                   (framework.empty() ? "" : framework + ":") + hostboot + "]",
               "--dex-file=" + apk_path, "--dex-location=" + apk_path,
               "--oat-file=" + tmp + ".odex", "--android-root=" + home,
               "--host", "-j" + std::to_string(cores)});
  std::vector<char*> cargv;
  for (std::string& a : argv)
    cargv.push_back(a.data());
  cargv.push_back(nullptr);

  const pid_t pid = ::fork();
  if (pid < 0) {
    clean();
    return kRuntimeError;
  }
  if (pid == 0) {
    const int fd =
        ::open(log.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd >= 0) {
      ::dup2(fd, 1);
      ::dup2(fd, 2);
    }
    ::setpriority(PRIO_PROCESS, 0, 10);
    // a4l blocks SIGTERM for its own threads (log/shutdown.h); the compiler is
    // to end by it.
    sigset_t none;
    sigemptyset(&none);
    ::sigprocmask(SIG_SETMASK, &none, nullptr);
    ::execv(cargv[0], cargv.data());
    ::_exit(127);
  }
  int status = 0;
  while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
  const std::string odex = (dir / (stem + ".odex")).string();
  const std::string vdex = (dir / (stem + ".vdex")).string();
  const bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0 &&
                  ::rename((tmp + ".vdex").c_str(), vdex.c_str()) == 0 &&
                  ::rename((tmp + ".odex").c_str(), odex.c_str()) == 0;
  clean();
  // One that a signal stopped was not tried to its end.
  if (ok || WIFEXITED(status))
    note();
  if (!ok) {
    std::fprintf(stderr, "dexopt: not compiled: dex2oat failed (see %s)\n",
                 log.c_str());
    return kRuntimeError;
  }
  std::remove(log.c_str());
  std::uintmax_t size = fs::file_size(odex, ec);
  std::fprintf(stderr, "dexopt: %ju bytes of %s code in %s\n",
               ec ? std::uintmax_t{0} : size, isa.c_str(), odex.c_str());
  return kOk;
}

int cmd_verify(const std::vector<std::string>& args) {
  namespace pkg = acl::pkg;
  std::string path;
  std::vector<std::string> pins;
  for (const std::string& a : args) {
    std::string v;
    if (match_opt(a, "--signer", v)) {
      std::string bad;
      if (!split_signers(v, pins, bad)) {
        std::fprintf(stderr, "verify: '%s' is not a SHA-256 digest\n",
                     bad.c_str());
        return kUsage;
      }
    } else if (!a.empty() && a[0] == '-') {
      std::fprintf(stderr, "verify: unknown option '%s'\n", a.c_str());
      return kUsage;
    } else if (path.empty()) {
      path = a;
    } else {
      std::fprintf(stderr, "verify: unexpected argument '%s'\n", a.c_str());
      return kUsage;
    }
  }
  if (path.empty()) {
    std::fprintf(stderr, "verify: missing <app.apk>\n");
    return kUsage;
  }
  pkg::ZipError zerr;
  auto apk = pkg::Apk::open(path, zerr);
  if (!apk.has_value()) {
    std::fprintf(stderr, "verify: cannot open %s: [%s] %s\n", path.c_str(),
                 pkg::zip_status_name(zerr.status), zerr.message.c_str());
    return kUsage;
  }
  const auto t0 = std::chrono::steady_clock::now();
  const pkg::SigResult sig = pkg::verify_signature(*apk);
  const double ms = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - t0)
                        .count();
  std::printf("status: %s\n", pkg::sig_status_name(sig.status));
  if (!sig.verified()) {
    std::printf("reason: %s\n", sig.message.c_str());
    return kRuntimeError;
  }
  std::printf("scheme: %s\n", pkg::sig_scheme_name(sig.scheme));
  for (const pkg::ApkSigner& s : sig.signers)
    std::printf("signer: %s\n", s.cert_sha256.c_str());
  if (sig.has_rotation_lineage)
    std::printf("lineage: present, not validated\n");
  std::printf("bytes: %zu\ntime_ms: %.1f\n", apk->bytes().size(), ms);
  for (const std::string& pin : pins) {
    if (pkg::signer_matches(sig, pin))
      return kOk;
  }
  if (!pins.empty()) {
    std::printf("pinned: no match\n");
    return kRuntimeError;
  }
  return kOk;
}

// --split, the broker side (ADR-0009): run the app in a child a4l process and
// keep the display, the input devices and the APK verification here. The
// child is this binary with ACL_SPLIT_FD set; its presenter is a proxy over
// that socket (wm/split_present.h). `apk_path` is the file already admitted,
// the verified copy when the policy enforces; the child is told not to verify
// again.
// A colon-separated list of paths with every relative one made absolute. A
// confined child starts in "/", so a path relative to this process's
// directory would not name the same file there.
std::string absolute_list(std::string_view list) {
  std::string out;
  while (!list.empty()) {
    const std::size_t c = list.find(':');
    const std::string_view part = list.substr(0, c);
    if (!part.empty()) {
      if (!out.empty())
        out += ':';
      out += std::filesystem::absolute(part).lexically_normal().string();
    }
    if (c == std::string_view::npos)
      break;
    list.remove_prefix(c + 1);
  }
  return out;
}

// For Java, whose user.dir is / as on Android, a relative path is another file
// than for a4l. Absolute ones stay as they are written: a boot image is found
// by them.
std::string java_path(const std::string& path) {
  if (path.empty() || path.front() == '/')
    return path;
  return std::filesystem::absolute(path).lexically_normal().string();
}

// The same for each path of the lists the app's Java reads from the
// environment.
void make_java_env_absolute() {
  for (const char* name :
       {"ACL_ART_BOOTCLASSPATH", "ACL_ART_FRAMEWORK", "ACL_ART_FRAMEWORK_RES",
        "ACL_ART_HOST_BOOTSTRAP", "ACL_ART_LIBPATH", "ACL_BIONIC_SYSROOT",
        "ACL_PACKAGES_DIR", "ACL_SPLIT_APKS", "ACL_WEBVIEW_APK"}) {
    const char* value = std::getenv(name);
    if (value == nullptr || *value == '\0')
      continue;
    std::string out;
    std::string_view list = value;
    for (;;) {
      const std::size_t c = list.find(':');
      out += java_path(std::string(list.substr(0, c)));
      if (c == std::string_view::npos)
        break;
      out += ':';
      list.remove_prefix(c + 1);
    }
    if (out != value)
      ::setenv(name, out.c_str(), 1);
  }
}

struct SplitOptions {
  bool confine = true;     // --split, as opposed to --split=unconfined
  bool share_net = false;  // --net=host
  std::vector<std::string> ro_paths;  // --framework, --classpath
  std::vector<std::string> rw_paths;  // --cache
};

#if ACL_HAVE_GL && ACL_HAVE_GST
// GStreamer finds its plugins by scanning them, which it does by starting a
// scanner program: something the app process may not do (the filter has no
// execve), and loading every installed plugin is not something it should do
// either. So the scan is done here, before the app process exists, by this
// binary in the same sandbox and so over the same files, and written to a
// directory the app process only reads. The app process is told to take that
// registry as it is. Without one it scans in its own process.
[[maybe_unused]] void prepare_gst_registry(const char* self,
                                           acl::confine::Launch& launch,
                                           std::vector<std::string>& env) {
  // Whatever happens below, no scanner program.
  env.emplace_back("GST_REGISTRY_FORK=no");
  // Beside the apps' cache directories. A package name has a dot in it and
  // this name has none.
  const std::string dir =
      (std::filesystem::path(launch.cache_dir).parent_path() / "gst").string();
  struct stat st{};
  if ((::mkdir(dir.c_str(), 0700) != 0 && errno != EEXIST) ||
      ::lstat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode) ||
      st.st_uid != ::geteuid()) {
    acl::log::w(kTag, "split: {} is not a directory of this user", dir);
    return;
  }
  // The number goes up when the app process's view changes in a way a plugin
  // can see: GStreamer rescans a plugin when its file changes, not when what
  // the plugin found does, so a registry made in the old view would keep the
  // old answer. 2: the DRM class entry, without which the VA plugin
  // registered no decoder. 3: a V4L2 decoder's sysfs entries, without which
  // the V4L2 stateless plugin registered none.
  const std::string file = dir + "/registry-3.bin";
  ::unlink((dir + "/registry.bin").c_str());
  ::unlink((dir + "/registry-2.bin").c_str());
  // The same view as the app process will have, less the app's own
  // directories: nothing an app wrote is read here.
  acl::confine::Plan plan = launch.plan;
  plan.rw = {dir};
  std::vector<std::string> helper_env = launch.env;
  helper_env.push_back("GST_REGISTRY=" + file);
  const auto t0 = std::chrono::steady_clock::now();
  const int rc = acl::confine::run_in_sandbox(plan, {self, "gst-registry"},
                                              helper_env, 60'000);
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now() - t0)
                      .count();
  if (rc != 0 || ::access(file.c_str(), R_OK) != 0) {
    acl::log::w(kTag,
                "split: no GStreamer plugin registry for the app process "
                "(status {}, {} ms); it scans the plugins itself",
                rc, ms);
    return;
  }
  acl::log::i(kTag, "split: GStreamer plugin registry current ({} ms)", ms);
  launch.plan.ro.push_back(dir);
  env.push_back("GST_REGISTRY=" + file);
  env.emplace_back("GST_REGISTRY_UPDATE=no");
}
#endif

int run_split(const acl::pkg::Apk& apk,
              const std::string& apk_path,
              const std::vector<std::string>& args,
              const SplitOptions& opt) {
#if ACL_HAVE_VULKAN && ACL_HAVE_WCS
  char self[4096];
  const ssize_t self_len = ::readlink("/proc/self/exe", self, sizeof(self) - 1);
  if (self_len <= 0) {
    acl::log::e(kTag, "split: cannot resolve /proc/self/exe");
    return kRuntimeError;
  }
  self[self_len] = '\0';

  int dw = 0, dh = 0, dscale = 120;
  if (!acl::wm::query_display(dw, dh, dscale))
    dw = dh = 0;  // no compositor: the child runs headless
  // This process's presenter draws the child's frames at the scale the
  // child's density is set from (its display, below, carries it in 120ths).
  acl::wm::set_display_scale(dscale);

  auto [broker_end, child_end] = acl::ipc::Channel::make_pair();
  if (!broker_end.valid()) {
    acl::log::e(kTag, "split: socketpair failed: {}", std::strerror(errno));
    return kRuntimeError;
  }

  // The child's command line: this one, minus what the broker already did.
  std::vector<std::string> argv_s = {
      self, "run",
      std::filesystem::absolute(apk_path).lexically_normal().string()};
  bool positional_seen = false;
  for (const std::string& a : args) {
    if (a.rfind("--split", 0) == 0 || a.rfind("--verify", 0) == 0 ||
        a.rfind("--signer", 0) == 0 || a.rfind("--net", 0) == 0)
      continue;
    if (!a.empty() && a[0] != '-' && !positional_seen) {
      positional_seen = true;  // the APK path, replaced above
      continue;
    }
    bool rewritten = false;
    for (const std::string_view key :
         {"--framework=", "--classpath=", "--cache="}) {
      if (a.rfind(key, 0) == 0) {
        argv_s.push_back(std::string(key) +
                         absolute_list(std::string_view(a).substr(key.size())));
        rewritten = true;
      }
    }
    if (!rewritten)
      argv_s.push_back(a);
  }
  argv_s.emplace_back("--verify=off");

  // The package name, from the APK this process admitted. It names the app's
  // directories and its window; neither is the child's to choose.
  acl::pkg::Manifest manifest;
  acl::pkg::ZipError merr;
  if (auto mbytes = apk.read("AndroidManifest.xml", merr))
    (void)acl::pkg::parse_manifest(*mbytes, manifest);
  const std::string package_dir = acl::pkg::safe_package_dir(manifest.package);

  // Confinement (ADR-0009 C4): the plan for bubblewrap, which becomes the
  // program this process starts, and the child's environment as an allowlist.
  static constexpr int kChildFd = 3;
  std::vector<std::string> env_s;
  if (opt.confine) {
    acl::confine::SeccompMode mode{};
    const char* mode_text = std::getenv("ACL_SPLIT_SECCOMP");
    if (!acl::confine::parse_seccomp_mode(mode_text ? mode_text : "", mode)) {
      acl::log::e(kTag, "split: bad $ACL_SPLIT_SECCOMP '{}' (errno|kill|off)",
                  mode_text);
      return kUsage;
    }
    if (mode != acl::confine::SeccompMode::Off &&
        acl::confine::allowed_syscalls().empty()) {
      acl::log::e(kTag,
                  "split: a4l has no system call list for this architecture, "
                  "so it cannot confine the app process; --split=unconfined "
                  "runs it without confinement");
      return kBackendUnavailable;
    }
    acl::confine::Inputs in;
    in.apk = argv_s[2];
    in.package_dir = package_dir;
    in.ro_paths = opt.ro_paths;
    in.rw_paths = opt.rw_paths;
    in.share_net = opt.share_net;
    acl::confine::Launch launch;
    std::string why;
    if (!acl::confine::plan_launch(in, environ, launch, why)) {
      acl::log::e(kTag,
                  "split: cannot confine the app process: {}; "
                  "--split=unconfined runs it without confinement",
                  why);
      return kBackendUnavailable;
    }
    std::vector<std::string> gst_env;
#if ACL_HAVE_GL && ACL_HAVE_GST
    prepare_gst_registry(self, launch, gst_env);
#endif
    const std::vector<std::string> wrap = acl::confine::bwrap_argv(launch.plan);
    argv_s.insert(argv_s.begin(), wrap.begin(), wrap.end());
    env_s = std::move(launch.env);
    env_s.insert(env_s.end(), gst_env.begin(), gst_env.end());
    env_s.push_back("ACL_SPLIT_CONFINED=" +
                    acl::confine::describe_namespaces(!opt.share_net));
    acl::log::i(kTag,
                "split: confining the app process: {} read-only path(s), "
                "data {}, cache {}, {} device node(s), network {}, seccomp {}",
                launch.plan.ro.size(), launch.data_dir, launch.cache_dir,
                launch.plan.devices.size(),
                opt.share_net ? "shared with the host" : "none",
                mode == acl::confine::SeccompMode::Off    ? "OFF"
                : mode == acl::confine::SeccompMode::Kill ? "kill"
                                                          : "errno");
    if (mode == acl::confine::SeccompMode::Off)
      acl::log::w(kTag,
                  "split: $ACL_SPLIT_SECCOMP=off: the app process has "
                  "every system call");
    if (opt.share_net)
      acl::log::w(kTag,
                  "split: --net=host: the app process can reach every "
                  "abstract socket and local service of this host, "
                  "an X server among them");
  } else {
    // Unconfined: the caller's environment, minus the route to the
    // compositor and what the broker decides.
    static constexpr std::string_view kDropped[] = {
        "WAYLAND_DISPLAY=",  "WAYLAND_SOCKET=",    "ACL_APK_VERIFY=",
        "ACL_APK_SIGNER=",   "ACL_SPLIT_FD=",      "ACL_SPLIT_DISPLAY=",
        "ACL_SPLIT_BROKER=", "ACL_SPLIT_CONFINED="};
    for (char** e = environ; e != nullptr && *e != nullptr; ++e) {
      const std::string_view v(*e);
      bool drop = false;
      for (const std::string_view d : kDropped)
        drop = drop || v.rfind(d, 0) == 0;
      if (!drop)
        env_s.emplace_back(v);
    }
    env_s.push_back("ACL_SPLIT_BROKER=" + std::to_string(::getpid()));
    acl::log::w(kTag,
                "split: --split=unconfined: nothing confines the app "
                "process");
  }
  bool gpu_set = false;
  for (const std::string& e : env_s)
    gpu_set = gpu_set || e.rfind("ACL_PRESENT_GPU=", 0) == 0;
  env_s.push_back("ACL_SPLIT_FD=" + std::to_string(kChildFd));
  env_s.push_back("ACL_SPLIT_DISPLAY=" + std::to_string(dw) + "x" +
                  std::to_string(dh) + "@" + std::to_string(dscale));
  if (!gpu_set)
    env_s.emplace_back("ACL_PRESENT_GPU=1");  // the path that crosses

  std::vector<char*> argv, envp;
  for (std::string& a : argv_s)
    argv.push_back(a.data());
  argv.push_back(nullptr);
  for (std::string& e : env_s)
    envp.push_back(e.data());
  envp.push_back(nullptr);

  posix_spawn_file_actions_t fa;
  posix_spawn_file_actions_init(&fa);
  posix_spawn_file_actions_adddup2(&fa, child_end.native_handle(), kChildFd);
  // The child inherits the socket and the standard streams, nothing else
  // this process happens to hold open. A confined child gets no terminal
  // input either.
  acl::confine::spawn_close_from(&fa, kChildFd + 1);
  if (opt.confine)
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
  pid_t pid = 0;
  posix_spawnattr_t sa;
  const bool unblocked = acl::confine::spawn_unblocked(&sa);
  const int rc = ::posix_spawn(&pid, argv[0], &fa, unblocked ? &sa : nullptr,
                               argv.data(), envp.data());
  if (unblocked)
    posix_spawnattr_destroy(&sa);
  posix_spawn_file_actions_destroy(&fa);
  child_end.close();
  if (rc != 0) {
    acl::log::e(kTag, "split: posix_spawn failed: {}", std::strerror(rc));
    return kRuntimeError;
  }
  acl::log::i(kTag, "split: app process {} started; this process is the broker",
              pid);

  acl::wm::BrokerOptions broker_options;
  // "app" is safe_package_dir()'s answer for an APK with no usable package
  // name; such a window keeps the id the child gives, cleaned.
  if (package_dir != "app")
    broker_options.app_id = package_dir;
  // The app process has no audio device; its streams are played here, by
  // whatever ACL_AUDIO selects in this process.
  broker_options.audio_sink = acl::audio::make_device_sink;
  const acl::wm::BrokerStats stats = acl::wm::serve_split_child(
      broker_end, acl::wm::presenter_open, broker_options);
  broker_end.close();

  // The child leaves on its own when the socket closes. Give it 3 s.
  int wstatus = 0;
  bool reaped = false;
  for (int i = 0; i < 150 && !reaped; ++i) {
    reaped = ::waitpid(pid, &wstatus, WNOHANG) == pid;
    if (!reaped) {
      const timespec ts{0, 20'000'000};
      ::nanosleep(&ts, nullptr);
    }
  }
  if (!reaped) {
    ::kill(pid, SIGKILL);
    ::waitpid(pid, &wstatus, 0);
  }
  // Bubblewrap reports a child killed by signal N as exit status 128 + N.
  const bool signaled =
      reaped && (WIFSIGNALED(wstatus) || (opt.confine && WIFEXITED(wstatus) &&
                                          WEXITSTATUS(wstatus) > 128));
  acl::log::i(kTag,
              "split: app process ended ({}); {} frame(s) presented, {} input "
              "event(s) forwarded, {} message(s) rejected, {} datagram(s) from "
              "the app and {} to it, {} video frame(s) shown, {} audio "
              "frame(s) to the audio sink and {} dropped",
              !reaped              ? "killed after the window closed"
              : signaled           ? "signaled"
              : WIFEXITED(wstatus) ? "exited"
                                   : "stopped",
              stats.frames, stats.inputs, stats.rejected, stats.from_child,
              stats.to_child, stats.video_frames, stats.audio_frames,
              stats.audio_dropped);
  if (!reaped || stats.window_closed)
    return kOk;
  if (WIFEXITED(wstatus) && !signaled)
    return WEXITSTATUS(wstatus);
  return kRuntimeError;
#else
  (void)apk;
  (void)apk_path;
  (void)args;
  (void)opt;
  acl::log::e(kTag,
              "split: this build has no GPU present path (needs Vulkan and "
              "wcs); --split is unavailable");
  return kBackendUnavailable;
#endif
}

// The child side of --split: adopt the broker's socket before anything opens
// a display. Returns false if ACL_SPLIT_FD is set but unusable.
bool adopt_split_child() {
  const char* e = std::getenv("ACL_SPLIT_FD");
  if (e == nullptr || *e == '\0')
    return true;
  const int fd = std::atoi(e);
  struct stat st{};
  if (fd < 3 || ::fstat(fd, &st) != 0 || !S_ISSOCK(st.st_mode)) {
    std::fprintf(stderr, "a4l: $ACL_SPLIT_FD '%s' is not a socket\n", e);
    return false;
  }
  int w = 0, h = 0, scale = 120;  // WxH@scale, the scale in 120ths
  if (const char* d = std::getenv("ACL_SPLIT_DISPLAY"))
    std::sscanf(d, "%dx%d@%d", &w, &h, &scale);
  // Die with the broker. If it went away before the prctl took effect, the
  // parent is no longer the pid it gave. A confined child's parent is
  // bubblewrap, which dies with the broker itself.
  ::prctl(PR_SET_PDEATHSIG, SIGKILL);
  const char* confined = std::getenv("ACL_SPLIT_CONFINED");
  const char* broker = std::getenv("ACL_SPLIT_BROKER");
  if (confined == nullptr && broker != nullptr && *broker != '\0' &&
      ::getppid() != static_cast<pid_t>(std::atol(broker))) {
    std::fprintf(stderr, "a4l: the split broker is gone\n");
    return false;
  }
  // Confined (ADR-0009 C4): install the system call filter now, before the
  // APK is opened, and refuse to go on unless this process is where the
  // broker meant it to be.
  if (confined != nullptr) {
    acl::confine::SeccompMode mode{};
    const char* mode_text = std::getenv("ACL_SPLIT_SECCOMP");
    std::string why;
    if (!acl::confine::parse_seccomp_mode(mode_text ? mode_text : "", mode)) {
      why = "bad $ACL_SPLIT_SECCOMP";
    } else if (mode != acl::confine::SeccompMode::Off) {
      acl::confine::install_filter(mode == acl::confine::SeccompMode::Kill
                                       ? acl::confine::Deny::Kill
                                       : acl::confine::Deny::Errno,
                                   why);
    }
    if (why.empty()) {
      acl::confine::SelfCheck check;
      check.host_namespaces = confined;
      check.ipc_fd = fd;
      check.expect_filter = mode != acl::confine::SeccompMode::Off;
      why = acl::confine::verify_confined(check);
    }
    if (!why.empty()) {
      std::fprintf(stderr, "a4l: the app process is not confined: %s\n",
                   why.c_str());
      return false;
    }
    acl::log::i(kTag,
                "split: app process confined ({}system call filter, "
                "own user, mount, pid and ipc namespaces)",
                mode == acl::confine::SeccompMode::Off ? "NO " : "");
    ::unsetenv("ACL_SPLIT_CONFINED");
  }
  ::unsetenv("ACL_SPLIT_FD");
  ::unsetenv("WAYLAND_DISPLAY");
  acl::wm::split_child_install(fd, w, h, scale);
  return true;
}

int cmd_run(const std::vector<std::string>& args) {
  namespace r = acl::runtime;

  // Android's GPU drivers link GLSL ES that Mesa's linker refuses, and games
  // ship it: a uniform declared in two stages at different precisions (a vertex
  // shader's highp default against a fragment shader's mediump; Zwift's
  // cube-map shader). Mesa's driconf option allow_glsl_relaxed_es accepts that,
  // derivatives in ES 1.00 shaders and stages of different ES versions in one
  // program; nothing else. It helps where mediump stays 32-bit (V3D, llvmpipe);
  // a driver that lowers mediump to 16 bits (radeonsi) still refuses such a
  // program on its types. It is read when the app's first display is made; a
  // value already set wins.
  ::setenv("allow_glsl_relaxed_es", "true", 0);
  if (const std::string v = acl::runtime::panfrost_debug(
          "/sys/class/drm", std::getenv("PAN_MESA_DEBUG"));
      !v.empty())
    ::setenv("PAN_MESA_DEBUG", v.c_str(), 1);

  // The app's clock: bionic takes the zone from TZ, and HostBootstrap gives it
  // to libcore from there. Neither has the device's settings, and both fell
  // back to GMT. Set from the host's zone unless TZ already says.
  if (const char* tz = std::getenv("TZ"); tz == nullptr || *tz == '\0') {
    const std::string zone = acl::runtime::host_time_zone(
        nullptr, acl::runtime::timezone_file_path(),
        acl::runtime::localtime_path());
    if (!zone.empty()) {
      ::setenv("TZ", zone.c_str(), 1);
      acl::runtime::set_time_zone_from_host(true);  // follow its changes
    }
  }

  // The WebView: Google's where the Play Store put it there and it is newer
  // than the one a4l was given, which nothing updates. Before the confinement
  // plan, which lets the app read the file this names. ACL_WEBVIEW=builtin
  // keeps to the one given.
  if (const char* which = std::getenv("ACL_WEBVIEW");
      which == nullptr || std::strcmp(which, "builtin") != 0) {
    const char* given = std::getenv("ACL_WEBVIEW_APK");
    const std::string have = given != nullptr ? given : "";
    const std::vector<std::string> abis = acl::pkg::Apk::host_abi_candidates();
    const std::string best =
        acl::broker::newest_webview(acl::broker::default_packages_dir(), have,
                                    abis.empty() ? "" : abis.front());
    if (best != have) {
      // The broker is told the one given, for the next start to choose again.
      ::setenv("ACL_WEBVIEW_GIVEN", have.c_str(), 1);
      ::setenv("ACL_WEBVIEW_APK", best.c_str(), 1);
      acl::log::i(kTag, "WebView: the installed one, {}", best);
    }
  }

  std::string apk_path;
  std::string vm_name;
  std::string main_class;
  std::string service_class;
  // --background: no Activity and no window; the app runs for other apps'
  // bindings to its Services (#155), as the app broker starts it.
  bool background = false;
  // --process: the app's process this run is (android:process), ":name" or a
  // full name; empty for the main one.
  std::string process_arg;
  std::string cal_class;
  std::string cache_dir;
  std::vector<std::string> extra_classpath;
  std::vector<std::string> framework_dirs;
  bool convert_dex = false;
  bool present = false;
  bool split = false;
  SplitOptions split_opt;
  bool net_flag_seen = false;
  std::string present_frames;
  acl::pkg::VerifyPolicy verify_policy;
  if (const char* e = std::getenv("ACL_APK_VERIFY"); e && *e) {
    if (!acl::pkg::parse_verify_mode(e, verify_policy.mode)) {
      std::fprintf(stderr, "run: bad $ACL_APK_VERIFY '%s' (off|warn|require)\n",
                   e);
      return kUsage;
    }
  }
  if (const char* e = std::getenv("ACL_APK_SIGNER"); e && *e) {
    std::string bad;
    if (!split_signers(e, verify_policy.signers, bad)) {
      std::fprintf(stderr,
                   "run: $ACL_APK_SIGNER '%s' is not a SHA-256 digest\n",
                   bad.c_str());
      return kUsage;
    }
  }
  bool signer_flag_seen = false;

  // Split a colon-separated path list into `out`, skipping empties.
  const auto split_paths = [](const std::string& v,
                              std::vector<std::string>& out) {
    for (std::size_t start = 0; start <= v.size();) {
      const std::size_t colon = v.find(':', start);
      const std::size_t end = colon == std::string::npos ? v.size() : colon;
      if (end > start)
        out.push_back(v.substr(start, end - start));
      if (colon == std::string::npos)
        break;
      start = colon + 1;
    }
  };

  for (const std::string& a : args) {
    std::string v;
    if (a == "--convert-dex") {
      convert_dex = true;
    } else if (a == "--background") {
      background = true;
    } else if (match_opt(a, "--process", v)) {
      process_arg = v;
    } else if (a == "--present") {
      present = true;
    } else if (a == "--split") {
      split = true;
    } else if (match_opt(a, "--split", v)) {
      if (v != "confined" && v != "unconfined") {
        std::fprintf(stderr, "run: bad --split '%s' (confined|unconfined)\n",
                     v.c_str());
        return kUsage;
      }
      split = true;
      split_opt.confine = v == "confined";
    } else if (match_opt(a, "--net", v)) {
      if (v != "none" && v != "host") {
        std::fprintf(stderr, "run: bad --net '%s' (none|host)\n", v.c_str());
        return kUsage;
      }
      net_flag_seen = true;
      split_opt.share_net = v == "host";
    } else if (match_opt(a, "--present-frames", v)) {
      present = true;
      present_frames = v;
    } else if (match_opt(a, "--vm", v)) {
      vm_name = v;
    } else if (match_opt(a, "--framework", v)) {
      split_paths(v, framework_dirs);  // vendored android.* boot classpath
    } else if (match_opt(a, "--service", v)) {
      service_class = v;
    } else if (match_opt(a, "--cal", v)) {
      cal_class = v;
    } else if (match_opt(a, "--main", v)) {
      main_class = v;
    } else if (match_opt(a, "--classpath", v)) {
      split_paths(v, extra_classpath);  // colon-separated, appended in order
    } else if (match_opt(a, "--cache", v)) {
      cache_dir = v;
    } else if (match_opt(a, "--ivi-surface-id", v)) {
      // ivi-shell: the window is an ivi_surface under this id. The presenter
      // reads the two variables (wm/shell_env.h); under --split that is the
      // broker, which is this process.
      char* end = nullptr;
      const unsigned long id = std::strtoul(v.c_str(), &end, 0);
      if (v.empty() || *end != '\0' || id == 0 || id > 0xfffffffful) {
        std::fprintf(stderr, "run: bad --ivi-surface-id '%s' (1..4294967295)\n",
                     v.c_str());
        return kUsage;
      }
      ::setenv("ACL_WL_SHELL", "ivi", 1);
      ::setenv("ACL_IVI_SURFACE_ID", v.c_str(), 1);
    } else if (match_opt(a, "--verify", v)) {
      if (!acl::pkg::parse_verify_mode(v, verify_policy.mode)) {
        std::fprintf(stderr, "run: bad --verify '%s' (off|warn|require)\n",
                     v.c_str());
        return kUsage;
      }
    } else if (match_opt(a, "--signer", v)) {
      if (!signer_flag_seen)
        verify_policy.signers.clear();  // the flag replaces $ACL_APK_SIGNER
      signer_flag_seen = true;
      std::string bad;
      if (!split_signers(v, verify_policy.signers, bad)) {
        std::fprintf(stderr, "run: --signer '%s' is not a SHA-256 digest\n",
                     bad.c_str());
        return kUsage;
      }
    } else if (!a.empty() && a[0] == '-') {
      std::fprintf(stderr, "run: unknown option '%s'\n", a.c_str());
      return kUsage;
    } else if (apk_path.empty()) {
      apk_path = a;
    } else {
      std::fprintf(stderr, "run: unexpected argument '%s'\n", a.c_str());
      return kUsage;
    }
  }
  if (apk_path.empty()) {
    std::fprintf(stderr, "run: missing <app.apk>\n");
    return kUsage;
  }
  // A package name in place of a path: the app installed in the package
  // directory, its newest version with the splits beside it. A file of that
  // name in the current directory is still a file.
  if (apk_path.find('/') == std::string::npos &&
      acl::broker::valid_package(apk_path) &&
      ::access(apk_path.c_str(), F_OK)) {
    const std::string dir = acl::broker::default_packages_dir();
    const std::string base = acl::broker::installed_apk(dir, apk_path);
    if (base.empty()) {
      std::fprintf(
          stderr, "run: %s is not installed in %s\n", apk_path.c_str(),
          dir.empty() ? "a package directory (none is set)" : dir.c_str());
      return kUsage;
    }
    if (const std::string splits = acl::broker::installed_splits(base);
        !splits.empty())
      ::setenv("ACL_SPLIT_APKS", splits.c_str(), 1);
    else
      ::unsetenv("ACL_SPLIT_APKS");
    acl::log::i(kTag, "{} is installed: running {}", apk_path, base);
    apk_path = base;
  }

  // Select the backend.
  r::Backend backend = r::default_backend();
  if (!vm_name.empty() && !r::parse_backend(vm_name, backend)) {
    std::fprintf(stderr, "run: unknown --vm '%s' (art|jvm|null)\n",
                 vm_name.c_str());
    return kUsage;
  }

  apk_path = java_path(apk_path);
  cache_dir = java_path(cache_dir);
  for (std::string& p : extra_classpath)
    p = java_path(p);

  // Open and inspect the APK.
  acl::pkg::ZipError zerr;
  auto apk = acl::pkg::Apk::open(apk_path, zerr);
  if (!apk.has_value()) {
    acl::log::e(kTag, "cannot open {}: [{}] {}", apk_path,
                acl::pkg::zip_status_name(zerr.status), zerr.message);
    return kUsage;
  }
  // With an enforcing policy the APK is replaced by a private, verified copy
  // here, before the manifest is parsed or anything is extracted.
  std::string verified_lib_dir;
  acl::pkg::SigResult signature;
  if (enforces(verify_policy)
          ? !admit_verified_copy(apk, apk_path, verify_policy, verified_lib_dir,
                                 signature)
          : !admit_in_place(*apk, verify_policy, signature)) {
    return kRuntimeError;
  }
  std::vector<Split> split_apks;
  if (!admit_splits(*apk, signature, verify_policy, split_apks))
    return kRuntimeError;
  // The broker stops here: the APK is admitted, and everything it supplies
  // runs in the child.
  if (!process_arg.empty() && !valid_process_arg(process_arg)) {
    std::fprintf(stderr,
                 "run: --process takes \":name\" or a process name of letters, "
                 "digits, '.', '_' and ':'\n");
    return kUsage;
  }
  if (background && (split || present)) {
    std::fprintf(stderr,
                 "run: --background has no window and runs in this process: "
                 "not with --present or --split\n");
    return kUsage;
  }
  if (background) {
    // No core file of a process another one waits on: that one is not told of
    // the crash until the file is written, 17 s for Chrome's page process on a
    // phone. 1 rather than 0, which a core_pattern that is a program ignores
    // (core(5)).
    const char* keep = std::getenv("ACL_BACKGROUND_CORE");
    rlimit core{};
    if ((keep == nullptr || std::strcmp(keep, "1") != 0) &&
        ::getrlimit(RLIMIT_CORE, &core) == 0 && core.rlim_max > 0) {
      core.rlim_cur = 1;
      ::setrlimit(RLIMIT_CORE, &core);
    }
  }
  if (net_flag_seen && !(split && split_opt.confine)) {
    std::fprintf(stderr, "run: --net applies to a confined --split only\n");
    return kUsage;
  }
  if (split) {
    for (const auto* list : {&framework_dirs, &extra_classpath}) {
      for (const std::string& p : *list)
        split_opt.ro_paths.push_back(absolute_list(p));
    }
#ifdef ACL_DEFAULT_FRAMEWORK
    split_opt.ro_paths.emplace_back(ACL_DEFAULT_FRAMEWORK);
#endif
#ifdef ACL_DEFAULT_ANDROID_JAR
    split_opt.ro_paths.emplace_back(ACL_DEFAULT_ANDROID_JAR);
#endif
    for (const Split& s : split_apks)
      split_opt.ro_paths.push_back(s.path);
    // What a4l installs for ART to load (libsoundpool.so): the app process
    // opens it from here by path (runtime/jvm_vm.cpp).
    split_opt.ro_paths.emplace_back(ACL_PKGLIBDIR);
    if (!cache_dir.empty())
      split_opt.rw_paths.push_back(absolute_list(cache_dir));
    return run_split(*apk, apk_path, args, split_opt);
  }

  std::vector<std::string> dex_files;
  for (const auto& e : apk->entries()) {
    if (e.name.rfind("classes", 0) == 0 && e.name.size() > 4 &&
        e.name.compare(e.name.size() - 4, 4, ".dex") == 0 &&
        e.name.find('/') == std::string::npos) {
      dex_files.push_back(e.name);
    }
  }
  std::vector<std::string> abis = apk->native_abis();
  // An app bundle keeps its native libraries in its ABI split, not in
  // base.apk, and Android extracts them from there. The splits installed with
  // the base come in ACL_SPLIT_APKS; the first with libraries for this host is
  // where they are read from. The APKs are run as they were signed.
  std::optional<acl::pkg::Apk> abi_split;
  if (acl::pkg::Apk::select_abi(abis).empty()) {
    for (const auto& [path, split_manifest, has_code] : split_apks) {
      if (abi_split)
        break;
      acl::pkg::ZipError split_error{};
      std::optional<acl::pkg::Apk> split =
          acl::pkg::Apk::open(path, split_error);
      if (!split)
        continue;
      std::vector<std::string> split_abis = split->native_abis();
      if (acl::pkg::Apk::select_abi(split_abis).empty())
        continue;
      acl::log::i(kTag, "native libs: from the split {}", path);
      abis = std::move(split_abis);
      abi_split = std::move(split);
    }
  }
  const acl::pkg::Apk& lib_apk = abi_split ? *abi_split : *apk;

  acl::log::i(kTag, "opened {} ({} entries, {} dex, abis=[{}])", apk_path,
              apk->entries().size(), dex_files.size(), [&] {
                std::string s;
                for (std::size_t i = 0; i < abis.size(); ++i) {
                  if (i)
                    s += ',';
                  s += abis[i];
                }
                return s;
              }());
  if (dex_files.empty()) {
    acl::log::w(kTag, "no classes*.dex found — nothing to execute");
  }

  // Parse the manifest for package identity and the launch class.
  acl::pkg::Manifest manifest;
  acl::pkg::ZipError merr;
  if (auto mbytes = apk->read("AndroidManifest.xml", merr)) {
    if (acl::pkg::AxmlError ae = acl::pkg::parse_manifest(*mbytes, manifest)) {
      acl::log::w(kTag, "manifest parse failed: [{}] {}",
                  acl::pkg::axml_status_name(ae.status), ae.message);
    } else {
      acl::log::i(kTag, "package={} versionCode={} minSdk={} targetSdk={}",
                  manifest.package.empty() ? "?" : manifest.package,
                  manifest.version_code ? *manifest.version_code : 0,
                  manifest.min_sdk ? *manifest.min_sdk : -1,
                  manifest.target_sdk ? *manifest.target_sdk : -1);
    }
  } else {
    acl::log::w(kTag, "no AndroidManifest.xml: [{}] {}",
                acl::pkg::zip_status_name(merr.status), merr.message);
  }

  // What the feature splits declare is the app's: the launcher may be in one
  // (Chrome's is).
  for (const Split& s : split_apks) {
    manifest.activities.insert(manifest.activities.end(),
                               s.manifest.activities.begin(),
                               s.manifest.activities.end());
  }

  // With ACL_BROKER set, the app registers with the app broker before the VM
  // starts: the broker gives the package its uid (ACL_APP_UID, which Java
  // reads at start) and the connection BinderLink uses to reach other apps.
  // The process name the app's Java side reports (ACL_PROCESS), for a run of
  // one of the app's other processes. Cleared otherwise, so a value inherited
  // from elsewhere does not rename this run.
  std::string process_name;
  if (!process_arg.empty() && !manifest.package.empty()) {
    process_name =
        process_arg[0] == ':' ? manifest.package + process_arg : process_arg;
    if (process_name == manifest.package)
      process_name.clear();
  } else if (process_arg.empty() && processes_apart()) {
    // The process the manifest puts the first Activity in, or for a run in
    // the background the application's. Android Auto has every component in
    // ":projection" and ends a run under another name. Only where the app's
    // processes run apart: otherwise this run hosts every component, as the
    // main process.
    std::string_view first;
    if (!main_class.empty())
      first = main_class;
    else if (const acl::pkg::Activity* a = manifest.launcher();
             a && !background)
      first = a->name;
    process_name = manifest.process_of(first);
    if (process_name.rfind(manifest.package + ":", 0) != 0)
      process_name.clear();
  }
  if (process_name.empty()) {
    ::unsetenv("ACL_PROCESS");
  } else {
    ::setenv("ACL_PROCESS", process_name.c_str(), 1);
    acl::log::i(kTag, "process: {}", process_name);
  }
#if !ACL_HAVE_DESKTOP_ENTRY
  // Built with -Ddesktop_entry=disabled: an install session in this app
  // writes no desktop entry, whatever the environment says. Before the app
  // registers, so the apps the broker starts from its record have it too.
  ::setenv("ACL_INSTALL_DESKTOP", "0", 1);
#endif
  // A run of another of the app's processes registers under that process's
  // name, and leaves no launch record: the broker started it from one.
  if (!manifest.package.empty()) {
    std::vector<std::string> run_args = args;
    if (!g_runtime_dir.empty())
      run_args.push_back("--runtime=" + g_runtime_dir);
    const bool registered = acl::broker::register_app(
        manifest.package, process_name, apk_path, run_args,
        process_arg.empty() || process_name.empty());
    // On its own it hosts every component after all.
    if (!registered && process_arg.empty()) {
      ::unsetenv("ACL_PROCESS");
      process_name.clear();
    }
    show_process_name(process_name.empty() ? manifest.package : process_name);
  }

  // Resolve the launch class: explicit --main wins, else the manifest launcher.
  if (main_class.empty()) {
    if (const acl::pkg::Activity* launch = manifest.launcher()) {
      // launch_class() follows an <activity-alias> to its real targetActivity
      // (the alias name is not an instantiable class — e.g. Spotify's
      // com.spotify.music.MainActivity alias).
      main_class = launch->launch_class();
      acl::log::i(kTag, "launch activity: {}", main_class);
    }
  } else {
    // An alias named with --main is followed the same way.
    for (const acl::pkg::Activity& act : manifest.activities) {
      if (act.name == main_class) {
        main_class = act.launch_class();
        break;
      }
    }
  }

  // --service with --present: the service gets a window. The host layer's
  // MediaBrowseActivity binds it and draws its browse tree, as a car's media
  // app does for an app that has no screen of its own; it reads the service's
  // name from ACL_MEDIA_SERVICE.
  const bool browse_window = !service_class.empty() && present;
  if (browse_window) {
    ::setenv("ACL_MEDIA_SERVICE", service_class.c_str(), 1);
    main_class = "org.acl.internal.MediaBrowseActivity";
    acl::log::i(kTag, "browse window for {}", service_class);
  }

  make_java_env_absolute();

  // Configure the runtime. The APK is passed on the classpath; extraction to a
  // real DEX/OAT cache is a later step (needs the framework boot classpath).
  r::VmConfig cfg;
  cfg.classpath = {apk_path};
  // The feature splits' code, after the base's, as Android has them on the one
  // class path of an app that does not ask for isolated splits. One that does
  // has a class loader for each (SplitLoaders.java).
  const bool isolated = manifest.isolated_splits;
  ::setenv("ACL_ISOLATED_SPLITS", isolated ? "1" : "0", 1);
  for (const Split& s : split_apks) {
    if (s.has_code && !isolated)
      cfg.classpath.push_back(s.path);
  }
  cfg.classpath.insert(cfg.classpath.end(), extra_classpath.begin(),
                       extra_classpath.end());
  // Shared libraries the platform provides (<uses-library>), from the
  // runtime's directory of them. They go after the APK, so a class the app
  // ships itself wins, as it does on Android. An app that targets an API
  // level below 28 has org.apache.http.legacy without asking, as on Android 9
  // and later.
  {
    std::vector<std::string> libs = manifest.uses_libraries;
    if (manifest.target_sdk.has_value() && *manifest.target_sdk < 28)
      libs.emplace_back("org.apache.http.legacy");
    const char* dir = std::getenv("ACL_SHARED_LIBS");
    std::vector<std::string> added;
    for (const std::string& name : libs) {
      if (!acl::pkg::is_library_name(name) ||
          std::find(added.begin(), added.end(), name) != added.end())
        continue;
      const std::string jar = dir != nullptr && *dir != '\0'
                                  ? std::string(dir) + "/" + name + ".jar"
                                  : std::string();
      struct stat st{};
      if (!jar.empty() && ::stat(jar.c_str(), &st) == 0 &&
          S_ISREG(st.st_mode)) {
        cfg.classpath.push_back(jar);
        added.push_back(name);
        acl::log::i(kTag, "shared library {}", name);
      } else {
        acl::log::i(kTag, "shared library {} is not in this runtime", name);
      }
    }
  }
  cfg.cache_dir = cache_dir;
  cfg.package_name =
      manifest.package;  // injected into the entry point's Context
  cfg.application_name =
      manifest
          .application_name;  // app Application, created before the Activity
  cfg.application_theme =
      manifest.application_theme;  // applied to the app Context's theme
  // A per-activity android:theme overrides the application theme for the
  // launched activity — many apps declare a NoActionBar activity theme so they
  // can setSupportActionBar their own Toolbar (the application theme keeps the
  // DarkActionBar). Prefer the launcher activity's theme when set.
  if (const acl::pkg::Activity* launch = manifest.launcher();
      launch != nullptr && launch->theme != 0) {
    cfg.application_theme = launch->theme;
    acl::log::i(kTag, "using launcher activity theme resId=0x{:x}",
                launch->theme);
  }
  cfg.present = present;  // show the rendered content view via wm/ (wcs)
  if (!present_frames.empty())
    cfg.present_frames = std::strtoull(present_frames.c_str(), nullptr, 10);

  // Native libraries (NDK): extract the app's lib/<abi>/*.so for this host's
  // ABI to a per-app dir and point java.library.path at it, so
  // System.loadLibrary(name) resolves lib<name>.so. An ABI mismatch (e.g. an
  // arm-only app on an x86_64 host) is reported, not extracted. Real apps ship
  // bionic-linked .so, which load only when host-arch-compatible AND through
  // the bionic bridge (Phase 4 / ADR-5, R-6); this wires the front of that
  // path. See docs/ndk-scope.md.
  if (!abis.empty()) {
    const std::string abi = acl::pkg::Apk::select_abi(abis);
    if (abi.empty()) {
      acl::log::w(
          kTag,
          "native libs present but no host-compatible ABI (see abis above); "
          "System.loadLibrary will fail (needs arch match + bionic bridge)");
    } else {
      // A verified copy keeps its libraries beside it. Otherwise they go
      // under a4l's cache by package name, which comes from the manifest and
      // is reduced to a safe directory name first.
      std::string libdir = verified_lib_dir;
      std::string lib_error;
      if (libdir.empty()) {
        const std::string root = acl::pkg::private_cache_root(lib_error);
        if (!root.empty()) {
          libdir = root + "/" + acl::pkg::safe_package_dir(manifest.package) +
                   "/lib";
        }
      }
      int nlibs = 0;
      if (libdir.empty() || !acl::pkg::extract_native_libs(lib_apk, abi, libdir,
                                                           nlibs, lib_error)) {
        if (enforces(verify_policy)) {
          acl::log::e(kTag, "native libs: {}; refusing to run", lib_error);
          return kRuntimeError;
        }
        acl::log::w(kTag, "native libs: {}; System.loadLibrary may fail",
                    lib_error);
      }
      cfg.options.push_back("-Djava.library.path=" + libdir);
      acl::log::i(kTag, "native libs: {} lib(s) for abi '{}' -> {}", nlibs, abi,
                  libdir);
      // Hand the extracted dir to the bionic loader as an extra search path, so
      // an app lib's NEEDED on a *sibling* app lib resolves (the staged sysroot
      // only carries bionic itself). The loader is gated on ACL_BIONIC_LINKER;
      // setting this when it is unset is inert. An explicit ACL_BIONIC_APP_LIBS
      // from the environment wins (overwrite=0) so a caller can point the
      // search elsewhere. See jvm_vm register_ndk_loadlibrary_override +
      // docs/ndk-scope.md.
      ::setenv("ACL_BIONIC_APP_LIBS", libdir.c_str(), 0);
    }
  }

  // Boot classpath = the android.* framework (ADR-0002). Precedence:
  // --framework, then $ACL_FRAMEWORK, then the staged default (framework/ ->
  // build/framework/classes, baked in at build time) so `a4l run <apk>`
  // resolves android.* out of the box.
  cfg.boot_classpath = framework_dirs;
  if (const char* env = std::getenv("ACL_FRAMEWORK")) {
    split_paths(env, cfg.boot_classpath);
  }
#ifdef ACL_DEFAULT_FRAMEWORK
  if (cfg.boot_classpath.empty() &&
      std::filesystem::exists(ACL_DEFAULT_FRAMEWORK)) {
    cfg.boot_classpath.push_back(
        ACL_DEFAULT_FRAMEWORK);  // staged framework/ classes
    // The api-33 android.jar stub layer resolves AFTER our shims (so our
    // classes with real behavior win) and fills the rest of android.*
    // (ADR-0002). $ACL_ANDROID_JAR overrides the baked-in default.
    std::string android_jar;
    if (const char* j = std::getenv("ACL_ANDROID_JAR"))
      android_jar = j;
#ifdef ACL_DEFAULT_ANDROID_JAR
    if (android_jar.empty())
      android_jar = ACL_DEFAULT_ANDROID_JAR;
#endif
    if (!android_jar.empty() && std::filesystem::exists(android_jar)) {
      cfg.boot_classpath.push_back(android_jar);
    }
  }
#endif
  if (!cfg.boot_classpath.empty()) {
    acl::log::i(kTag, "framework boot classpath: {} entr{}",
                cfg.boot_classpath.size(),
                cfg.boot_classpath.size() == 1 ? "y" : "ies");
  }

  // DEX->JVM: convert each classes*.dex to JVM classes and add them to the
  // classpath so the backend can load DEX-derived classes. A stock JVM cannot
  // load DEX at all, so conversion is implied for the jvm backend.
  const bool do_convert = convert_dex || backend == r::Backend::Jvm;
  if (do_convert && !dex_files.empty()) {
    int dex_index = 0;
    for (const std::string& dex_name : dex_files) {
      const int idx = dex_index++;
      auto db = apk->read(dex_name, zerr);
      if (!db) {
        acl::log::w(kTag, "convert-dex: cannot read {}", dex_name);
        continue;
      }
      acl::dex::DexError de;
      auto dx = acl::dex::DexFile::parse(*db, de);
      if (!dx) {
        acl::log::w(kTag, "convert-dex: parse {} failed: {}", dex_name,
                    de.message);
        continue;
      }
      // A work dir unique per process AND per DEX, so concurrent `a4l run`
      // invocations (and multi-dex within one) never clobber each other's
      // classes.
      acl::dex::ConvertOptions opts;
      opts.work_dir = (std::filesystem::temp_directory_path() /
                       ("acl-" + std::to_string(::getpid()) + "-dex-" +
                        std::to_string(idx)))
                          .string();
      acl::dex::ConvertResult cr;
      if (acl::dex::DexError ce = acl::dex::convert(*dx, opts, cr)) {
        acl::log::w(kTag, "convert-dex: {} failed: {}", dex_name, ce.message);
        continue;
      }
      acl::log::i(kTag, "convert-dex: {} -> {} ({} classes)", dex_name,
                  cr.classpath_dir, cr.classes.size());
      cfg.classpath.push_back(cr.classpath_dir);
    }
  }

  r::Error err;
  auto vm = r::create_vm(backend, cfg, err);
  if (vm == nullptr) {
    acl::log::e(kTag, "runtime backend '{}' unavailable: {}",
                r::backend_name(backend), err.message);
    return kBackendUnavailable;
  }

  if (r::Error e = vm->start()) {
    acl::log::e(kTag, "vm start failed: [{}] {}", r::status_name(e.status),
                e.message);
    return kRuntimeError;
  }

  // The VM (and possibly in-process native runtimes like Chromium's WebView) is
  // now live. Terminate the process directly on a kill signal rather than
  // letting the default action / any handler race those native threads into a
  // JNI-on-a-dying-VM crash (see end_run). ART leaves SIGTERM/SIGINT at their
  // defaults, so this only overrides "terminate" with "close the devices,
  // then terminate". A JVM sets its own while it starts: set again.
  acl::shutdown::end_on_signals();

  if (background) {
    if (r::Error e = vm->run_background()) {
      acl::log::e(kTag, "background run failed: [{}] {}",
                  r::status_name(e.status), e.message);
      end_run(kRuntimeError);
    }
  } else if (!service_class.empty() && !browse_window) {
    // Automotive media path: host a MediaBrowserService (no Views, no
    // launcher).
    if (r::Error e = vm->call_media_browser(service_class)) {
      acl::log::e(kTag, "host service {} failed: [{}] {}", service_class,
                  r::status_name(e.status), e.message);
      vm->shutdown();
      return kRuntimeError;
    }
  } else if (!cal_class.empty()) {
    // Automotive Car App Library path: host a CarAppService (template tree, no
    // Views).
    if (r::Error e = vm->call_car_app(cal_class)) {
      acl::log::e(kTag, "host CarAppService {} failed: [{}] {}", cal_class,
                  r::status_name(e.status), e.message);
      vm->shutdown();
      return kRuntimeError;
    }
  } else if (main_class.empty()) {
    acl::log::w(kTag,
                "no launcher activity in the manifest and no --main given; "
                "VM started, nothing invoked");
  } else {
    // Prefer the Android Activity lifecycle; fall back to a static main() for
    // self-contained apps (or when no framework Activity is on the boot
    // classpath).
    r::Error e = vm->call_activity_lifecycle(main_class);
    if (e.status == r::Status::NotApplicable) {
      acl::log::i(kTag, "{} is not an Activity; invoking static main()",
                  main_class);
      e = vm->call_static_main(main_class, {});
    }
    if (e) {
      acl::log::e(kTag, "launch {} failed: [{}] {}", main_class,
                  r::status_name(e.status), e.message);
      end_run(kRuntimeError);  // app may have spun up WebView/native threads —
                               // no DestroyJavaVM
    }
  }

  end_run(kOk);  // Android-style process exit (no DestroyJavaVM race with
                 // native threads)
}

void dump_methods(const char* kind,
                  const std::vector<acl::dex::DexMethod>& ms) {
  for (const acl::dex::DexMethod& m : ms) {
    std::string params;
    for (std::size_t i = 0; i < m.param_types.size(); ++i) {
      if (i)
        params += ", ";
      params += m.param_types[i];
    }
    std::printf("    %s%s %s(%s) [%s%s]\n", m.is_static() ? "static " : "",
                m.return_type.c_str(), m.name.c_str(), params.c_str(), kind,
                m.has_code() ? ", code" : "");
  }
}

int cmd_dex(const std::vector<std::string>& args) {
  if (args.size() != 1) {
    std::fprintf(stderr, "dex: expected exactly one <file>\n");
    return kUsage;
  }
  const std::string& path = args[0];

  // Accept a raw .dex or an .apk (from which classes.dex is extracted).
  std::vector<std::uint8_t> bytes;
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    std::fprintf(stderr, "dex: cannot open %s\n", path.c_str());
    return kUsage;
  }
  bytes.assign(std::istreambuf_iterator<char>(in),
               std::istreambuf_iterator<char>());
  const bool is_dex =
      bytes.size() >= 4 && std::memcmp(bytes.data(), "dex\n", 4) == 0;
  if (!is_dex) {
    acl::pkg::ZipError zerr;
    auto apk = acl::pkg::Apk::open(path, zerr);
    if (!apk.has_value()) {
      std::fprintf(stderr, "dex: %s is neither a dex nor a readable apk: %s\n",
                   path.c_str(), zerr.message.c_str());
      return kUsage;
    }
    auto db = apk->read("classes.dex", zerr);
    if (!db) {
      std::fprintf(stderr, "dex: no classes.dex in %s\n", path.c_str());
      return kUsage;
    }
    bytes = std::move(*db);
  }

  acl::dex::DexError err;
  auto dex = acl::dex::DexFile::parse(bytes, err);
  if (!dex.has_value()) {
    std::fprintf(stderr, "dex: parse failed: [%s] %s\n",
                 acl::dex::dex_status_name(err.status), err.message.c_str());
    return kRuntimeError;
  }

  std::printf("%zu class(es):\n", dex->classes().size());
  for (const acl::dex::DexClass& c : dex->classes()) {
    std::printf("  class %s%s%s\n", c.java_name.c_str(),
                c.super_name ? " extends " : "",
                c.super_name ? c.super_name->c_str() : "");
    dump_methods("direct", c.direct_methods);
    dump_methods("virtual", c.virtual_methods);
  }
  return kOk;
}

}  // namespace

// a4l check-runtime <lib>...: whether each JNI library file was built from
// the sources this a4l was built beside. The files are read, not loaded, so
// they may be for another machine and nothing in them runs. For a packager,
// and for a staging script. A stamp is the library's own statement: this
// finds a library that is out of date, and is no check of its origin.
int cmd_check_runtime(const std::vector<std::string>& args) {
  namespace r = acl::runtime;
  if (args.empty()) {
    std::fprintf(stderr,
                 "usage: a4l check-runtime <libacl_graphics_jni.so> "
                 "[<libacl_gles_jni.so>]\n");
    return kUsage;
  }
  int rc = kOk;
  for (const std::string& path : args) {
    const auto found = r::jni_stamp_read_file(path);
    if (!found) {
      std::printf(
          "%s: no source stamp (unreadable, older than the stamp, "
          "or not one of a4l's JNI libraries)\n",
          path.c_str());
      rc = kRuntimeError;
      continue;
    }
    const std::string_view want = r::jni_stamp_expected(found->kind);
    if (want.empty()) {
      std::printf("%s: stamped as '%s', a kind this a4l does not know\n",
                  path.c_str(), found->kind.c_str());
      rc = kRuntimeError;
    } else if (want == found->stamp) {
      std::printf("%s: %s, matches this a4l (%s)\n", path.c_str(),
                  found->kind.c_str(), found->stamp.c_str());
    } else {
      std::printf(
          "%s: %s, built from other sources than this a4l\n"
          "  library %s\n  a4l     %.*s\n",
          path.c_str(), found->kind.c_str(), found->stamp.c_str(),
          static_cast<int>(want.size()), want.data());
      rc = kRuntimeError;
    }
  }
  return rc;
}

int cmd_tone(const std::vector<std::string>& args) {
  acl::audio::ToneSpec spec;
  std::string v;
  for (const std::string& a : args) {
    if (match_opt(a, "--freq", v))
      spec.freq_hz = std::atoi(v.c_str());
    else if (match_opt(a, "--seconds", v))
      spec.seconds = std::atof(v.c_str());
    else if (match_opt(a, "--rate", v))
      spec.sample_rate = std::atoi(v.c_str());
    else if (match_opt(a, "--channels", v))
      spec.channels = std::atoi(v.c_str());
    else if (match_opt(a, "--amplitude", v))
      spec.amplitude = std::atof(v.c_str());
    else {
      std::fprintf(stderr, "a4l tone: unknown option '%s'\n", a.c_str());
      return kUsage;
    }
  }
  const std::uint64_t frames = acl::audio::play_tone(spec);
  acl::log::i(kTag, "tone: done, {} frames written", frames);
  return kOk;
}

// The child a4l runs the app in when /system needs a user namespace, and
// what it is sent: the parent passes on what would end it.
pid_t g_system_child = -1;
void forward_to_system_child(int sig) {
  if (g_system_child > 0)
    ::kill(g_system_child, sig);
}

// Run a4l again in a child of its own with /system made in a user namespace
// (runtime/system_root.h), and wait for it. False, with `why`, when the child
// could not make it; nothing is running then. True: the app ran, and its
// exit status is `status`.
// Where a4l keeps each app's data, one directory a package: made if it is
// not there, for the app's root to have it at /data/data. Empty without a
// home to keep it in.
std::string app_data_root() {
  std::string base;
  if (const char* x = std::getenv("XDG_DATA_HOME"); x != nullptr && *x == '/')
    base = x;
  else if (const char* h = std::getenv("HOME"); h != nullptr && *h == '/')
    base = std::string(h) + "/.local/share";
  if (base.empty())
    return {};
  std::error_code ec;
  std::filesystem::create_directories(base, ec);
  base += "/a4l";
  if (::mkdir(base.c_str(), 0700) != 0 && errno != EEXIST)
    return {};
  return base;
}

bool run_in_system_child(char** argv,
                         const std::string& dir,
                         const acl::runtime::RuntimeDirPlan& plan,
                         const std::string& tz,
                         const std::string& data_root,
                         int& status,
                         std::string& why) {
  int report[2];
  if (::pipe2(report, O_CLOEXEC) != 0) {
    why = std::string("pipe: ") + std::strerror(errno);
    return false;
  }
  char self[4096];
  const ssize_t n = ::readlink("/proc/self/exe", self, sizeof(self) - 1);
  if (n <= 0) {
    why = "cannot resolve /proc/self/exe";
    return false;
  }
  self[n] = '\0';
  const pid_t pid = ::fork();
  if (pid < 0) {
    why = std::string("fork: ") + std::strerror(errno);
    return false;
  }
  if (pid == 0) {
    // One thread here, which a user namespace needs.
    ::close(report[0]);
    std::string err;
    if (acl::runtime::bind_system_root(plan.system_dir, tz, data_root, true,
                                       err)) {
      ::setenv("ACL_RUNTIME_REEXEC", "1", 1);
      ::setenv("ACL_RUNTIME", dir.c_str(), 1);
      ::execv(self, argv);
      err = std::string("exec: ") + std::strerror(errno);
    }
    // The pipe closes on a successful exec; anything read is a failure.
    (void)!::write(report[1], err.data(), err.size());
    ::_exit(125);
  }
  ::close(report[1]);
  std::string got;
  char buf[512];
  for (;;) {
    const ssize_t r = ::read(report[0], buf, sizeof(buf));
    if (r > 0) {
      got.append(buf, static_cast<std::size_t>(r));
      continue;
    }
    if (r < 0 && errno == EINTR)
      continue;
    break;
  }
  ::close(report[0]);
  if (!got.empty()) {
    int ignored = 0;
    ::waitpid(pid, &ignored, 0);
    why = got;
    return false;
  }
  g_system_child = pid;
  acl::log::i(kTag,
              "runtime {}: {}/system is at /system for this app, in a user "
              "namespace (a4l waits for it as pid {})",
              dir, dir, static_cast<int>(pid));
  struct sigaction sa{};
  sa.sa_handler = forward_to_system_child;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = SA_RESTART;
  for (const int sig : {SIGTERM, SIGINT, SIGHUP, SIGQUIT})
    ::sigaction(sig, &sa, nullptr);
  int wstatus = 0;
  while (::waitpid(pid, &wstatus, 0) < 0 && errno == EINTR) {
  }
  status = WIFEXITED(wstatus)     ? WEXITSTATUS(wstatus)
           : WIFSIGNALED(wstatus) ? 128 + WTERMSIG(wstatus)
                                  : kRuntimeError;
  return true;
}

// a4l run --runtime=DIR (or ACL_RUNTIME=DIR): a runtime staged by
// tools/stage-runtime.sh is the one thing a4l is told, and it works out the
// ART home, the boot classpath, the bionic side, the boot image and the
// WebView APK from it, which a launcher script set one variable at a time.
// A variable already set wins, so one piece can still be pointed elsewhere.
//
// Libraries ART loads by a bare name are found through LD_LIBRARY_PATH as it
// was when the process started, so when the directory adds to it a4l runs
// itself again, once, with the environment complete. Returns -1 to go on,
// else the exit status. `args` loses the --runtime option.
int use_runtime_dir(char** argv, std::vector<std::string>& args) {
  namespace r = acl::runtime;
  std::string dir;
  for (auto it = args.begin() + 1; it != args.end(); ++it) {
    std::string v;
    if (match_opt(*it, "--runtime", v)) {
      dir = v;
      args.erase(it);
      break;
    }
  }
  if (dir.empty()) {
    const char* e = std::getenv("ACL_RUNTIME");
    if (e == nullptr || *e == '\0')
      return -1;
    dir = e;
  }
  r::RuntimeDirPlan plan;
  std::string error;
  if (!r::runtime_dir_plan(dir, r::runtime_dir_host_arch(), plan, error)) {
    std::fprintf(stderr, "run: --runtime: %s\n", error.c_str());
    return kUsage;
  }
  std::error_code abs_ec;
  g_runtime_dir = std::filesystem::absolute(dir, abs_ec).string();
  const bool again = std::getenv("ACL_RUNTIME_REEXEC") != nullptr;
  ::unsetenv("ACL_RUNTIME_REEXEC");
  const char* before = std::getenv("LD_LIBRARY_PATH");
  const std::string path_before = before != nullptr ? before : "";
  std::vector<std::string> kept;
  r::runtime_dir_apply(plan, &kept);
  // The runtime's zlib in front of the system's (runtime_dir.h). It can only
  // be put there as the process starts, so this is one more reason for the
  // second turn. That turn takes it out of LD_PRELOAD again: it is loaded by
  // then, and no program a4l or the app starts is to get it.
  bool preload = false;
  if (!again) {
    const std::string lib = r::runtime_dir_zlib_preload(
        plan, r::runtime_dir_host_arch(), std::getenv("ACL_ZLIB"));
    if (!lib.empty()) {
      const char* cur = std::getenv("LD_PRELOAD");
      ::setenv("LD_PRELOAD",
               r::preload_with(cur != nullptr ? cur : "", lib).c_str(), 1);
      ::setenv("ACL_ZLIB_PRELOAD", lib.c_str(), 1);
      preload = true;
    }
  } else if (const char* lib = std::getenv("ACL_ZLIB_PRELOAD");
             lib != nullptr && *lib != '\0') {
    const char* cur = std::getenv("LD_PRELOAD");
    const std::string rest = r::preload_without(cur != nullptr ? cur : "", lib);
    if (rest.empty())
      ::unsetenv("LD_PRELOAD");
    else
      ::setenv("LD_PRELOAD", rest.c_str(), 1);
    acl::log::i(kTag, "runtime {}: zlib is the runtime's ({})", dir, lib);
    ::unsetenv("ACL_ZLIB_PRELOAD");
  }
  // /system, which a4l makes for the app when the machine has none: in a
  // root of the process's own (runtime/system_root.h). ACL_NO_SYSTEM=1 does
  // without it. Made once, in the first turn; the second finds it there.
  bool made_system = false;
  std::error_code ec;
  const bool machine_has_system =
      std::filesystem::exists("/system/etc/fonts.xml", ec);
  if (!again && plan.has_system && !machine_has_system) {
    const char* no = std::getenv("ACL_NO_SYSTEM");
    std::string why;
    if (no != nullptr && *no != '\0' && std::strcmp(no, "0") != 0) {
      why = "ACL_NO_SYSTEM is set";
    } else {
      std::string tz = std::string(plan.art_dir) + "/com.android.tzdata";
      if (!std::filesystem::exists(tz + "/etc/tz/tzdata", ec))
        tz.clear();
      // Root makes it in place. Anyone else, or root without the right, in a
      // child: a user namespace wants a process of one thread.
      const std::string data_root = app_data_root();
      std::string in_place;
      if (::geteuid() == 0)
        made_system = r::bind_system_root(plan.system_dir, tz, data_root, false,
                                          in_place);
      if (!made_system) {
        int status = 0;
        if (run_in_system_child(argv, dir, plan, tz, data_root, status, why))
          return status;  // the app ran in the child, with /system
        if (!in_place.empty())
          why = in_place + "; " + why;
      }
    }
    if (made_system)
      acl::log::i(kTag, "runtime {}: {}/system is at /system for this app", dir,
                  dir);
    else
      acl::log::w(kTag,
                  "runtime {}: nothing is at /system ({}): a WebView crashes "
                  "without its fonts there, and a native engine (Flutter) "
                  "draws no text. Bind {}/system there",
                  dir, why, dir);
  }
  if (!again) {
    for (const std::string& k : kept)
      acl::log::i(kTag, "runtime {}: {} is set, and is used as it is", dir, k);
  }
  const char* after = std::getenv("LD_LIBRARY_PATH");
  if (again || (!made_system && !preload &&
                path_before == (after != nullptr ? after : "")))
    return -1;
  // Again, from the start, with the environment complete. The marker stops a
  // second turn; the directory is named in the environment for the new one.
  ::setenv("ACL_RUNTIME_REEXEC", "1", 1);
  ::setenv("ACL_RUNTIME", dir.c_str(), 1);
  char self[4096];
  const ssize_t n = ::readlink("/proc/self/exe", self, sizeof(self) - 1);
  if (n <= 0) {
    std::fprintf(stderr, "run: --runtime: cannot resolve /proc/self/exe\n");
    return kRuntimeError;
  }
  self[n] = '\0';
  ::execv(self, argv);
  std::fprintf(stderr, "run: --runtime: cannot run %s again: %s\n", self,
               std::strerror(errno));
  return kRuntimeError;
}

// a4l refresh [--packages=DIR]: compiles the installed apps for the runtime of
// ACL_RUNTIME and repairs their launcher entries (broker/refresh.h).
int cmd_refresh(const std::vector<std::string>& args) {
  namespace r = acl::runtime;
  std::string packages = acl::broker::default_packages_dir();
  for (const std::string& a : args) {
    std::string v;
    if (!match_opt(a, "--packages", v)) {
      std::fprintf(stderr, "usage: a4l refresh [--packages=DIR]\n");
      return kUsage;
    }
    packages = v;
  }
  if (const char* dir = std::getenv("ACL_RUNTIME");
      dir != nullptr && *dir != '\0') {
    r::RuntimeDirPlan plan;
    std::string error;
    if (!r::runtime_dir_plan(dir, r::runtime_dir_host_arch(), plan, error)) {
      std::fprintf(stderr, "refresh: %s\n", error.c_str());
      return kUsage;
    }
    r::runtime_dir_apply(plan, nullptr);
  }
  return acl::broker::refresh(packages);
}

int main(int argc, char** argv) {
  std::vector<std::string> args(argv + (argc > 0 ? 1 : 0), argv + argc);
  // A staged runtime (--runtime) is taken first, while this process has one
  // thread: it may give the process a mount namespace of its own, which a
  // user namespace allows only then, and it may run a4l again.
  if (!args.empty() && args.front() == "run") {
    if (const int rc = use_runtime_dir(argv, args); rc >= 0)
      return rc;
  }
  // The arguments lie one after another, each with its NUL.
  if (argc > 0) {
    g_args_begin = argv[0];
    g_args_size = static_cast<std::size_t>(argv[argc - 1] - argv[0]) +
                  std::strlen(argv[argc - 1]) + 1;
  }
  // Before any other thread: SIGTERM and SIGINT go to one thread of a4l's
  // own from here on, never to one inside a device driver (log/shutdown.h).
  acl::shutdown::begin();

  if (args.empty()) {
    print_version();
    print_roster();
    return kOk;
  }

  const std::string& cmd = args.front();
  if (cmd == "-h" || cmd == "--help") {
    print_usage();
    return kOk;
  }
  if (cmd == "-v" || cmd == "--version") {
    print_version();
    return kOk;
  }
  if (cmd == "run") {
    if (!adopt_split_child())
      return kRuntimeError;
    return cmd_run({args.begin() + 1, args.end()});
  }
#if ACL_HAVE_GL && ACL_HAVE_GST
  // Not a user command: the broker runs it in the sandbox ahead of a confined
  // app (prepare_gst_registry).
  if (cmd == "gst-registry")
    return acl::media::gst_start() ? kOk : kRuntimeError;
#endif
  // Not a user command: a4l starts it for a call that an app makes.
  if (cmd == "call-keeper")
    return acl::modem::run_call_keeper();
  if (cmd == "broker") {
    std::vector<const char*> rest;
    for (std::size_t i = 1; i < args.size(); ++i)
      rest.push_back(args[i].c_str());
    return acl::broker::run(static_cast<int>(rest.size()), rest.data());
  }
  if (cmd == "open") {
    std::vector<const char*> rest;
    for (std::size_t i = 1; i < args.size(); ++i)
      rest.push_back(args[i].c_str());
    return acl::broker::open_app(static_cast<int>(rest.size()), rest.data());
  }
  if (cmd == "dex") {
    return cmd_dex({args.begin() + 1, args.end()});
  }
  if (cmd == "verify") {
    return cmd_verify({args.begin() + 1, args.end()});
  }
  if (cmd == "profile") {
    return cmd_profile({args.begin() + 1, args.end()});
  }
  if (cmd == "refresh")
    return cmd_refresh({args.begin() + 1, args.end()});
  if (cmd == "dexopt") {
    return cmd_dexopt({args.begin() + 1, args.end()});
  }
  if (cmd == "tone") {
    return cmd_tone({args.begin() + 1, args.end()});
  }
  if (cmd == "check-runtime") {
    return cmd_check_runtime({args.begin() + 1, args.end()});
  }

  std::fprintf(stderr, "a4l: unknown command '%s'\n\n", cmd.c_str());
  print_usage();
  return kUsage;
}
