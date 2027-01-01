// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design (#155). No GPL-3.0 sources.
#include "broker/launch.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "broker/broker.h"
#include "log/log.h"

namespace acl::broker {
namespace {

constexpr const char* kTag = "acl.broker";

bool starts_with(std::string_view s, std::string_view p) {
  return s.substr(0, p.size()) == p;
}

bool clean(std::string_view s) {
  return s.size() <= kMaxLaunchString &&
         s.find_first_of(std::string_view("\n\r\0", 3)) == std::string::npos;
}

}  // namespace

bool launch_arg_kept(std::string_view arg) {
  if (arg.empty() || arg[0] != '-')
    return false;  // the APK
  // --process too: the broker adds the one it starts.
  static constexpr std::array<std::string_view, 9> kDropped = {
      "--present", "--split", "--net",         "--background", "--service",
      "--cal",     "--main",  "--convert-dex", "--process"};
  for (std::string_view d : kDropped) {
    if (arg == d || starts_with(arg, std::string(d) + "=") ||
        starts_with(arg, std::string(d) + "-"))
      return false;
  }
  return true;
}

bool launch_env_of_session(std::string_view name) {
  return name == "ACL_NOTIFY_QUIET_ENTRY";
}

bool launch_env_kept(std::string_view name) {
  // This run's own: its uid, its broker and descriptors, its turn through
  // --runtime, and --split's, which a run in the background does not use.
  static constexpr std::array<std::string_view, 12> kNever = {
      "ACL_APP_UID",        "ACL_BROKER",         "ACL_BROKER_FD",
      "ACL_BINDER_LINK_FD", "ACL_RUNTIME_REEXEC", "ACL_BWRAP",
      "ACL_SPLIT_FD",       "ACL_SPLIT_DISPLAY",  "ACL_SPLIT_BROKER",
      "ACL_SPLIT_CONFINED", "ACL_SPLIT_SECCOMP",  "ACL_PROCESS"};
  // Where the app keeps its data, so a run in the background has the data
  // the app has.
  static constexpr std::array<std::string_view, 5> kExact = {
      "LANG", "LD_LIBRARY_PATH", "XDG_DATA_HOME", "XDG_CACHE_HOME",
      "XDG_CONFIG_HOME"};
  if (name.empty() || name.find('=') != std::string_view::npos)
    return false;
  if (std::find(kNever.begin(), kNever.end(), name) != kNever.end())
    return false;
  // A run's own one-shot work, done again by every run the record starts:
  // the test hooks (timed taps and keys), the link it was launched with, and
  // the frame dump.
  if (starts_with(name, "ACL_TEST_") || name == "ACL_INTENT_VIEW_URI" ||
      name == "ACL_GPU_DUMP" || launch_env_of_session(name))
    return false;
  return starts_with(name, "ACL_") || starts_with(name, "ANDROID_") ||
         starts_with(name, "LC_") ||
         std::find(kExact.begin(), kExact.end(), name) != kExact.end();
}

bool launch_env_inherited(std::string_view name) {
  // The runtime and its files, how APKs are checked, the session's display
  // and services, and where data and packages are. Named one by one: a
  // variable that is new, or that somebody set for one run (a permission by
  // hand, a trace, a timeout, a window's shape), stays with that run.
  static constexpr std::array<std::string_view, 68> kInherited = {
      "ACL_ART_BOOTCLASSPATH",
      "ACL_ART_BOOT_IMAGE",
      "ACL_ART_FRAMEWORK",
      "ACL_ART_FRAMEWORK_RES",
      "ACL_ART_GLES_LIB",
      "ACL_ART_GRAPHICS_GPU",
      "ACL_ART_GRAPHICS_LIB",
      "ACL_ART_HOME",
      "ACL_ART_HOST",
      "ACL_ART_HOST_BOOTSTRAP",
      "ACL_ART_LIBPATH",
      "ACL_ART_NATIVE",
      "ACL_ART_OPTS",
      "ACL_GRAPHICS_FONT",
      "ACL_FONT_MONO",
      "ACL_FONT_SERIF",
      "ACL_NO_SYSTEM",
      "ACL_WEBVIEW_VULKAN",
      "ACL_PROCESSES",
      "ACL_NET_WIRED_AS_WIFI",
      "ACL_ART_SPLIT_VMLIB",
      "ACL_BIONIC_LINKER",
      "ACL_BIONIC_STUB",
      "ACL_BIONIC_SYSROOT",
      "ACL_FRAMEWORK",
      "ACL_RUNTIME",
      "ACL_USE_BOOT_IMAGE",
      "ACL_VM",
      "ACL_WEBVIEW",
      "ACL_WEBVIEW_APK",
      "ACL_ZLIB",
      "ACL_ZLIB_PRELOAD",
      "ACL_TZ_FILE_PATH",
      "ACL_TZ_LOCALTIME_PATH",
      "ACL_APK_VERIFY",
      "ACL_PACKAGES_DIR",
      "ACL_INSTALL_AOT",
      "ACL_INSTALL_DESKTOP",
      "ACL_DESKTOP_DATA_HOME",
      "ACL_AUDIO",
      "ACL_ALSA_DEVICE",
      "ACL_ALSA_MIXER",
      "ACL_AUDIO_CAPTURE_NODE",
      "ACL_BATTERY_BACKEND",
      "ACL_BT_BACKEND",
      "ACL_KEYSTORE_BACKEND",
      "ACL_MODEM_BACKEND",
      "ACL_NET_BACKEND",
      "ACL_NSD_BACKEND",
      "ACL_POWER_BACKEND",
      "ACL_STORAGE_BACKEND",
      "ACL_VIDEO_BACKEND",
      "ACL_VIDEO_DEVICE",
      "ACL_HWDEC_DEVICE",
      "ACL_KEYRING_PROMPT",
      "ACL_GEOCLUE_DESKTOP_ID",
      "ACL_GPSD",
      "ACL_DENSITY_DPI",
      "ACL_DISPLAY_SIZE",
      "ACL_DRM_DEVICE",
      "ACL_DRM_RENDER_NODE",
      "ACL_GL_BACKEND",
      "ACL_GL_RENDER_NODE",
      "ACL_PRESENT_EGL",
      "ACL_PRESENT_GPU",
      "ACL_PRESENT_LINEAR_ONLY",
      "ACL_WL_SHELL",
      "ACL_BROWSER"};
  if (!launch_env_kept(name))
    return false;
  return !starts_with(name, "ACL_") ||
         std::find(kInherited.begin(), kInherited.end(), name) !=
             kInherited.end();
}

void session_sound(const std::vector<std::string>& session, Launch* l) {
  static constexpr std::array<std::string_view, 4> kSound = {
      "ACL_AUDIO=", "ACL_ALSA_DEVICE=", "ACL_ALSA_MIXER=",
      "ACL_AUDIO_CAPTURE_NODE="};
  const auto is_sound = [](const std::string& e) {
    return std::any_of(kSound.begin(), kSound.end(),
                       [&](std::string_view k) { return starts_with(e, k); });
  };
  if (std::none_of(session.begin(), session.end(), [](const std::string& e) {
        return starts_with(e, "ACL_AUDIO=");
      }))
    return;
  std::erase_if(l->env, is_sound);
  std::copy_if(session.begin(), session.end(), std::back_inserter(l->env),
               is_sound);
}

void recorded_sound(const std::vector<std::string>& session, Launch* l) {
  if (std::none_of(l->env.begin(), l->env.end(), [](const std::string& e) {
        return starts_with(e, "ACL_AUDIO=");
      }))
    session_sound(session, l);
}

void inherit_launch(Launch* l) {
  static constexpr std::array<std::string_view, 4> kKept = {
      "--runtime", "--vm", "--framework", "--verify"};
  std::erase_if(l->args, [](const std::string& a) {
    return std::none_of(kKept.begin(), kKept.end(), [&](std::string_view k) {
      return a == k || (a.size() > k.size() && a[k.size()] == '=' &&
                        std::string_view(a).substr(0, k.size()) == k);
    });
  });
  std::erase_if(l->env, [](const std::string& e) {
    return !launch_env_inherited(
        std::string_view(e).substr(0, std::min(e.find('='), e.size())));
  });
  without_own_env(l);
}

void keep_given_webview(const char* given, Launch* l) {
  if (given == nullptr)
    return;
  static constexpr std::string_view kName = "ACL_WEBVIEW_APK=";
  std::erase_if(l->env,
                [](const std::string& e) { return starts_with(e, kName); });
  const std::string e = std::string(kName) + given;
  if (*given != '\0' && clean(e))
    l->env.push_back(e);
}

void without_own_env(Launch* l) {
  static constexpr std::array<std::string_view, 6> kOwn = {
      "ACL_SPLIT_APKS=",  "ACL_SPLIT_NAMES=",   "ACL_BIONIC_APP_LIBS=",
      "ACL_SHARED_LIBS=", "ACL_MEDIA_SERVICE=", "ACL_IVI_SURFACE_ID="};
  std::erase_if(l->env, [](const std::string& e) {
    return std::any_of(kOwn.begin(), kOwn.end(), [&](std::string_view own) {
      return std::string_view(e).substr(0, own.size()) == own;
    });
  });
}

void without_rseq(std::vector<std::string>* env) {
  static constexpr std::string_view kName = "GLIBC_TUNABLES=";
  static constexpr std::string_view kRseq = "glibc.pthread.rseq=";
  for (std::string& e : *env) {
    if (!starts_with(e, kName))
      continue;
    if (e.find(kRseq) == std::string::npos)
      e += (e.size() > kName.size() ? ":" : "") + std::string(kRseq) + "0";
    return;
  }
  env->push_back(std::string(kName) + std::string(kRseq) + "0");
}

bool valid_launch(const Launch& l) {
  if (l.apk.empty() || l.apk[0] != '/' || !clean(l.apk) ||
      l.args.size() > kMaxLaunchArgs || l.env.size() > kMaxLaunchEnv)
    return false;
  for (const std::string& a : l.args) {
    if (!clean(a) || !launch_arg_kept(a))
      return false;
  }
  for (const std::string& e : l.env) {
    const std::size_t eq = e.find('=');
    if (!clean(e) || eq == std::string::npos ||
        !launch_env_kept(std::string_view(e).substr(0, eq)))
      return false;
  }
  return true;
}

bool LaunchRecords::save(const std::string& package, const Launch& l) const {
  if (!valid_package(package) || !valid_launch(l))
    return false;
  std::error_code ec;
  std::filesystem::create_directories(std::filesystem::path(dir_).parent_path(),
                                      ec);
  if (::mkdir(dir_.c_str(), 0700) != 0 && errno != EEXIST) {
    log::w(kTag, "{}: {}", dir_, std::strerror(errno));
    return false;
  }
  std::string text = "apk " + l.apk + "\n";
  for (const std::string& a : l.args)
    text += "arg " + a + "\n";
  for (const std::string& e : l.env)
    text += "env " + e + "\n";
  const std::string path = dir_ + "/" + package;
  const std::string tmp = path + ".new";
  const int fd =
      ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
  if (fd < 0) {
    log::w(kTag, "{}: {}", tmp, std::strerror(errno));
    return false;
  }
  const bool ok = ::write(fd, text.data(), text.size()) ==
                      static_cast<ssize_t>(text.size()) &&
                  ::fsync(fd) == 0;
  ::close(fd);
  if (!ok || ::rename(tmp.c_str(), path.c_str()) != 0) {
    log::w(kTag, "{}: cannot write the record", path);
    ::unlink(tmp.c_str());
    return false;
  }
  return true;
}

bool LaunchRecords::load(const std::string& package, Launch& out) const {
  if (!valid_package(package))
    return false;
  std::ifstream in(dir_ + "/" + package);
  if (!in)
    return false;
  Launch l;
  std::string line;
  while (std::getline(in, line)) {
    if (starts_with(line, "apk ") && l.apk.empty())
      l.apk = line.substr(4);
    else if (starts_with(line, "arg "))
      l.args.push_back(line.substr(4));
    else if (starts_with(line, "env "))
      l.env.push_back(line.substr(4));
    else
      return false;
  }
  if (!valid_launch(l))
    return false;
  out = std::move(l);
  return true;
}

void LaunchRecords::remove(const std::string& package) const {
  if (valid_package(package))
    ::unlink((dir_ + "/" + package).c_str());
}

}  // namespace acl::broker
