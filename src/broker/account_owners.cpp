// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design. No GPL-3.0 sources.
#include "broker/account_owners.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fstream>
#include <sstream>

#include <fcntl.h>
#include <unistd.h>

#include "broker/broker.h"
#include "log/log.h"

namespace acl::broker {

namespace {
constexpr const char* kTag = "acl.broker";
}

bool valid_account_type(std::string_view type) {
  return !type.empty() && type.size() <= kMaxName &&
         std::all_of(type.begin(), type.end(),
                     [](char c) { return c > ' ' && c < 0x7f; });
}

bool AccountOwners::load() {
  owners_.clear();
  std::ifstream in(path_);
  if (!in) {
    if (errno == ENOENT)
      return true;
    log::e(kTag, "{}: {}", path_, std::strerror(errno));
    return false;
  }
  std::string line;
  int number = 0;
  while (std::getline(in, line)) {
    ++number;
    std::istringstream fields(line);
    std::string type, package, rest;
    if (!(fields >> type >> package) || (fields >> rest) ||
        !valid_account_type(type) || !valid_package(package) ||
        owners_.size() >= kMaxTypes || !owners_.emplace(type, package).second)
      log::w(kTag, "{}:{}: skipped", path_, number);
  }
  return true;
}

bool AccountOwners::set(const std::string& type, const std::string& package) {
  if (!valid_account_type(type) || !valid_package(package))
    return false;
  if (owner(type) == package)
    return true;
  std::map<std::string, std::string> next = owners_;
  next[type] = package;
  if (next.size() > kMaxTypes)
    return false;
  std::string text;
  for (const auto& [t, p] : next)
    text += t + " " + p + "\n";
  // Written beside the file and renamed over it, so it is always whole.
  const std::string tmp = path_ + ".new";
  const int fd =
      ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
  if (fd < 0) {
    log::e(kTag, "{}: {}", tmp, std::strerror(errno));
    return false;
  }
  const bool ok = ::write(fd, text.data(), text.size()) ==
                      static_cast<ssize_t>(text.size()) &&
                  ::fsync(fd) == 0;
  ::close(fd);
  if (!ok || ::rename(tmp.c_str(), path_.c_str()) != 0) {
    log::e(kTag, "{}: cannot be written", path_);
    ::unlink(tmp.c_str());
    return false;
  }
  owners_ = std::move(next);
  return true;
}

}  // namespace acl::broker
