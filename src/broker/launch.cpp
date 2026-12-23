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
      name == "ACL_GPU_DUMP")
    return false;
  return starts_with(name, "ACL_") || starts_with(name, "ANDROID_") ||
         starts_with(name, "LC_") ||
         std::find(kExact.begin(), kExact.end(), name) != kExact.end();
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
  without_own_env(l);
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
