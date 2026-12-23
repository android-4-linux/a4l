// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design. No GPL-3.0 sources.
#include "broker/installed.h"

#include <dirent.h>
#include <sys/stat.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <string_view>

#include "broker/broker.h"

namespace acl::broker {
namespace {

// A regular file, and not a link to one: the directory is written by install
// sessions only, which put no links in it.
bool regular(const std::string& path) {
  struct stat st{};
  return ::lstat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

// A version directory's name: decimal digits, a version code that fits.
bool version_of(std::string_view name, std::uint64_t& out) {
  // No leading zero: the name is the number as it is written back.
  if (name.empty() || name.size() > 19 || (name.size() > 1 && name[0] == '0'))
    return false;
  std::uint64_t v = 0;
  for (const char c : name) {
    if (c < '0' || c > '9')
      return false;
    v = v * 10 + static_cast<std::uint64_t>(c - '0');
  }
  out = v;
  return true;
}

// A name an install session gives a package's directory: Android's rule for
// a package name (AppInstaller.validPackageName). Segments of letters, digits
// and underscores, each starting with a letter, at least two of them. Stricter
// than valid_package, which a name with a leading '.' passes: the directories
// an install works in have such names.
bool package_dir_name(std::string_view name) {
  if (name.size() > 223)
    return false;
  bool start = true;
  bool dot = false;
  for (const char c : name) {
    const bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    if (letter || (!start && ((c >= '0' && c <= '9') || c == '_'))) {
      start = false;
    } else if (c == '.' && !start) {
      start = true;
      dot = true;
    } else {
      return false;
    }
  }
  return dot && !start;
}

// Calls `each` with every entry's name but "." and "..".
template <typename F>
void entries(const std::string& dir, F each) {
  DIR* d = ::opendir(dir.c_str());
  if (d == nullptr)
    return;
  while (const dirent* e = ::readdir(d)) {
    const std::string_view name = e->d_name;
    if (name != "." && name != "..")
      each(name);
  }
  ::closedir(d);
}

}  // namespace

std::string default_packages_dir() {
  if (const char* set = std::getenv("ACL_PACKAGES_DIR");
      set != nullptr && *set == '/')
    return set;
  if (const char* data = std::getenv("XDG_DATA_HOME");
      data != nullptr && *data == '/')
    return std::string(data) + "/a4l/packages";
  if (const char* home = std::getenv("HOME"); home != nullptr && *home == '/')
    return std::string(home) + "/.local/share/a4l/packages";
  return {};
}

std::string installed_apk(const std::string& dir, const std::string& package) {
  if (dir.empty() || !valid_package(package) || !package_dir_name(package))
    return {};
  const std::string home = dir + "/" + package;
  bool found = false;
  std::uint64_t best = 0;
  entries(home, [&](std::string_view name) {
    std::uint64_t v = 0;
    if (!version_of(name, v) || (found && v <= best))
      return;
    const std::string at = home + "/" + std::string(name);
    if (regular(at + "/package.properties") && regular(at + "/base.apk")) {
      found = true;
      best = v;
    }
  });
  return found ? home + "/" + std::to_string(best) + "/base.apk"
               : std::string();
}

std::string installed_splits(const std::string& base_apk) {
  const std::size_t slash = base_apk.rfind('/');
  if (slash == std::string::npos || slash == 0)
    return {};
  const std::string dir = base_apk.substr(0, slash);
  std::vector<std::string> found;
  entries(dir, [&](std::string_view name) {
    constexpr std::string_view kHead = "split_", kTail = ".apk";
    // A ':' would end the path in the list it goes into.
    if (name.size() <= kHead.size() + kTail.size() ||
        name.substr(0, kHead.size()) != kHead ||
        name.substr(name.size() - kTail.size()) != kTail ||
        name.find(':') != std::string_view::npos)
      return;
    std::string at = dir + "/" + std::string(name);
    if (regular(at))
      found.push_back(std::move(at));
  });
  std::sort(found.begin(), found.end());
  std::string out;
  for (const std::string& f : found) {
    if (!out.empty())
      out += ':';
    out += f;
  }
  return out;
}

std::vector<std::string> installed_packages(const std::string& dir,
                                            std::size_t limit) {
  std::vector<std::string> out;
  if (dir.empty())
    return out;
  entries(dir, [&](std::string_view name) {
    const std::string package(name);
    if (!installed_apk(dir, package).empty())
      out.push_back(package);
  });
  std::sort(out.begin(), out.end());
  if (out.size() > limit)
    out.resize(limit);
  return out;
}

}  // namespace acl::broker
