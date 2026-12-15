// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design. No GPL-3.0 sources.
//
// Which app has the authenticator for each account type (AccountManager), as
// the apps tell the broker, kept in a file so that the app is known, and can
// be started, when it is not running: one "type package" line per type. The
// accounts are not here: the app that has the authenticator keeps them.
#ifndef ACL_BROKER_ACCOUNT_OWNERS_H
#define ACL_BROKER_ACCOUNT_OWNERS_H

#include <cstddef>
#include <map>
#include <string>
#include <string_view>

namespace acl::broker {

// Whether `type` can be an account type the broker keeps: printable ASCII
// with no space, not empty, at most kMaxName bytes.
bool valid_account_type(std::string_view type);

class AccountOwners {
 public:
  static constexpr std::size_t kMaxTypes = 256;

  explicit AccountOwners(std::string path) : path_(std::move(path)) {}

  // Reads the file, if there is one; its directory is UidRegistry's. A line
  // that does not parse, or names a type already read, is skipped with a
  // warning. False only when the file exists and cannot be read.
  bool load();

  // Makes `package` the owner of `type`, and writes the file. False when the
  // two are not valid, there is no room, or the file cannot be written;
  // nothing is changed then.
  bool set(const std::string& type, const std::string& package);

  // The owner of `type`, or empty.
  std::string owner(const std::string& type) const {
    const auto it = owners_.find(type);
    return it == owners_.end() ? std::string() : it->second;
  }

  const std::map<std::string, std::string>& all() const { return owners_; }

 private:
  std::string path_;
  std::map<std::string, std::string> owners_;
};

}  // namespace acl::broker

#endif  // ACL_BROKER_ACCOUNT_OWNERS_H
