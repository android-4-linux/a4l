// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design (#155). No GPL-3.0 sources.
#include "broker/uid_registry.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "broker/broker.h"
#include "log/log.h"

namespace acl::broker {
namespace {

constexpr const char* kTag = "acl.broker";

// Makes each missing directory of `path`'s parent, 0700.
bool make_parents(const std::string& path) {
  for (std::size_t at = path.find('/', 1); at != std::string::npos;
       at = path.find('/', at + 1)) {
    const std::string dir = path.substr(0, at);
    if (::mkdir(dir.c_str(), 0700) != 0 && errno != EEXIST)
      return false;
  }
  return true;
}

}  // namespace

bool UidRegistry::load() {
  uids_.clear();
  next_ = kFirstUid;
  if (!make_parents(path_)) {
    log::e(kTag, "{}: {}", path_, std::strerror(errno));
    return false;
  }
  std::ifstream in(path_);
  if (!in) {
    if (errno == ENOENT)
      return true;
    log::e(kTag, "{}: {}", path_, std::strerror(errno));
    return false;
  }
  std::set<std::uint32_t> taken;
  std::string line;
  int number = 0;
  while (std::getline(in, line)) {
    ++number;
    std::istringstream fields(line);
    std::string package, rest;
    long long uid = 0;
    if (!(fields >> package >> uid) || (fields >> rest) ||
        !valid_package(package) || uid < kFirstUid || uid > kLastUid ||
        uids_.count(package) != 0 ||
        taken.count(static_cast<std::uint32_t>(uid)) != 0) {
      log::w(kTag, "{}:{}: skipped", path_, number);
      continue;
    }
    uids_[package] = static_cast<std::uint32_t>(uid);
    taken.insert(static_cast<std::uint32_t>(uid));
    if (static_cast<std::uint32_t>(uid) >= next_)
      next_ = static_cast<std::uint32_t>(uid) + 1;
  }
  return true;
}

std::uint32_t UidRegistry::uid_for(const std::string& package) {
  if (auto it = uids_.find(package); it != uids_.end())
    return it->second;
  if (!valid_package(package) || next_ > kLastUid)
    return 0;
  const std::uint32_t uid = next_;
  // Written before it is given, so a uid an app was told is in the file.
  const int fd =
      ::open(path_.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
  if (fd < 0) {
    log::e(kTag, "{}: {}", path_, std::strerror(errno));
    return 0;
  }
  const std::string line = package + " " + std::to_string(uid) + "\n";
  const bool ok = ::write(fd, line.data(), line.size()) ==
                      static_cast<ssize_t>(line.size()) &&
                  ::fsync(fd) == 0;
  ::close(fd);
  if (!ok) {
    log::e(kTag, "{}: cannot add {}", path_, package);
    return 0;
  }
  uids_[package] = uid;
  next_ = uid + 1;
  return uid;
}

}  // namespace acl::broker
