// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design (#155). No GPL-3.0 sources.
//
// The app broker's package-to-uid table, kept in a file so that a package has
// the same uid every time it runs: one "package uid" line per package, in the
// order they were given. A uid goes to one package and is never given again.
#ifndef ACL_BROKER_UID_REGISTRY_H
#define ACL_BROKER_UID_REGISTRY_H

#include <cstdint>
#include <map>
#include <string>

namespace acl::broker {

class UidRegistry {
 public:
  explicit UidRegistry(std::string path) : path_(std::move(path)) {}

  // Reads the file, if there is one. Lines that do not parse, name an invalid
  // package, a uid out of range or one already taken are skipped with a
  // warning. False only when the file exists and cannot be read, or its
  // directory cannot be made.
  bool load();

  // The package's uid; a new one, written to the file, for a package not
  // seen before. 0 when the range is used up or the file cannot be written.
  std::uint32_t uid_for(const std::string& package);

  // The package's uid, or 0 for one not seen before; gives none out.
  std::uint32_t find(const std::string& package) const {
    const auto it = uids_.find(package);
    return it == uids_.end() ? 0 : it->second;
  }

  std::size_t size() const { return uids_.size(); }

 private:
  std::string path_;
  std::map<std::string, std::uint32_t> uids_;
  std::uint32_t next_ = 0;
};

}  // namespace acl::broker

#endif  // ACL_BROKER_UID_REGISTRY_H
