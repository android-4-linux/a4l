// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code; tzset(3) and the /etc/timezone and
// /etc/localtime conventions of Debian and Fedora. No GPL-3.0 sources.
#include "runtime/time_zone.h"

#include <filesystem>
#include <fstream>
#include <system_error>

namespace acl::runtime {
namespace {

bool looks_like_zone(const std::string& z) {
  if (z.empty() || z.size() > 64 || z.front() == '/' ||
      z.find("..") != std::string::npos)
    return false;
  for (const char c : z) {
    const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                    (c >= '0' && c <= '9') || c == '/' || c == '_' ||
                    c == '+' || c == '-';
    if (!ok)
      return false;
  }
  return true;
}

}  // namespace

std::string host_time_zone(const char* tz_env,
                           const std::string& etc_timezone,
                           const std::string& localtime) {
  if (tz_env != nullptr && *tz_env != '\0') {
    std::string tz = tz_env[0] == ':' ? std::string(tz_env + 1) : tz_env;
    if (!tz.empty())
      return tz;
  }
  std::error_code ec;
  const std::string target =
      std::filesystem::read_symlink(localtime, ec).string();
  if (!ec) {
    constexpr const char* kTree = "zoneinfo/";
    const auto pos = target.rfind(kTree);
    if (pos != std::string::npos) {
      std::string zone =
          target.substr(pos + std::char_traits<char>::length(kTree));
      // The tree's posix/ and right/ copies name the same zones.
      for (const char* sub : {"posix/", "right/"})
        if (zone.rfind(sub, 0) == 0)
          zone.erase(0, std::char_traits<char>::length(sub));
      if (looks_like_zone(zone))
        return zone;
    }
  }
  if (std::ifstream in(etc_timezone); in) {
    std::string line;
    if (std::getline(in, line)) {
      const auto b = line.find_first_not_of(" \t\r");
      const auto e = line.find_last_not_of(" \t\r");
      if (b != std::string::npos) {
        line = line.substr(b, e - b + 1);
        if (looks_like_zone(line))
          return line;
      }
    }
  }
  return {};
}

}  // namespace acl::runtime
