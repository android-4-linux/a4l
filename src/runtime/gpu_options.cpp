// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code; the options are Mesa's documented
// environment variables. No GPL-3.0 sources.
#include "runtime/gpu_options.h"

#include <filesystem>
#include <system_error>

namespace acl::runtime {

std::string panfrost_debug(const std::string& drm_class, const char* current) {
  namespace fs = std::filesystem;
  if (current != nullptr)
    return {};
  std::error_code ec;
  for (fs::directory_iterator it(drm_class, ec), end; !ec && it != end;
       it.increment(ec)) {
    if (it->path().filename().string().rfind("renderD", 0) != 0)
      continue;
    std::error_code none;  // a node with no driver link is not Panfrost's
    if (fs::read_symlink(it->path() / "device/driver", none).filename() ==
        "panfrost")
      return "noafbc";
  }
  return {};
}

}  // namespace acl::runtime
