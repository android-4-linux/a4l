// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code; tzset(3) and the /etc/timezone and
// /etc/localtime conventions of Debian and Fedora. No GPL-3.0 sources.
#include "runtime/time_zone.h"

#include "log/log.h"

#include <poll.h>
#include <sys/inotify.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <thread>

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

std::string localtime_path() {
  const char* p = std::getenv("ACL_TZ_LOCALTIME_PATH");
  return p != nullptr && *p != '\0' ? p : "/etc/localtime";
}

std::string timezone_file_path() {
  const char* p = std::getenv("ACL_TZ_FILE_PATH");
  return p != nullptr && *p != '\0' ? p : "/etc/timezone";
}

namespace {
std::atomic<bool> g_from_host{false};
}  // namespace

void set_time_zone_from_host(bool from_host) {
  g_from_host = from_host;
}

bool time_zone_from_host() {
  return g_from_host;
}

bool watch_host_time_zone(std::string current,
                          std::function<void(const std::string&)> changed) {
  namespace fs = std::filesystem;
  const fs::path link = localtime_path();
  const fs::path file = timezone_file_path();
  const int fd = ::inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
  if (fd < 0)
    return false;
  // The link is replaced, not written: watch the directories, for the names.
  constexpr std::uint32_t kMask = IN_CREATE | IN_MOVED_TO | IN_MOVED_FROM |
                                  IN_DELETE | IN_CLOSE_WRITE | IN_ATTRIB;
  int watches = 0;
  for (const fs::path& dir : {link.parent_path(), file.parent_path()}) {
    if (!dir.empty() && ::inotify_add_watch(fd, dir.c_str(), kMask) >= 0)
      ++watches;
  }
  if (watches == 0) {
    ::close(fd);
    return false;
  }
  std::thread([fd, current = std::move(current), changed = std::move(changed),
               names = std::pair<std::string, std::string>(
                   link.filename().string(), file.filename().string()),
               link_s = link.string(), file_s = file.string()]() mutable {
    alignas(inotify_event) char buf[4096];
    for (;;) {
      pollfd p{fd, POLLIN, 0};
      if (::poll(&p, 1, -1) < 0) {
        if (errno == EINTR)
          continue;
        break;  // not one that passes; stop watching rather than spin
      }
      bool ours = false;
      ssize_t n;
      while ((n = ::read(fd, buf, sizeof(buf))) > 0) {
        for (char* at = buf; at < buf + n;) {
          const auto* ev = reinterpret_cast<const inotify_event*>(at);
          if ((ev->mask & IN_Q_OVERFLOW) != 0 ||  // events lost: look again
              (ev->len > 0 &&
               (names.first == ev->name || names.second == ev->name)))
            ours = true;
          at += sizeof(inotify_event) + ev->len;
        }
      }
      if (!ours)
        continue;
      // A change is a few events (unlink, create, rename): let them settle.
      for (pollfd q{fd, POLLIN, 0}; ::poll(&q, 1, 200) > 0; q.revents = 0) {
        while (::read(fd, buf, sizeof(buf)) > 0) {
        }
      }
      const std::string zone = host_time_zone(nullptr, file_s, link_s);
      if (zone.empty() || zone == current)
        continue;
      log::i("acl.runtime", "the host's time zone changed: now {}", zone);
      current = zone;
      changed(zone);
    }
    ::close(fd);
  }).detach();
  return true;
}

}  // namespace acl::runtime
