// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l; dlopen(3). No GPL-3.0 sources.
#include "svc/camera/source.h"

#include <dlfcn.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <system_error>

#include "acl_config.h"
#include "log/log.h"

namespace acl::svc::camera {
namespace {

constexpr const char* kTag = "acl.svc.camera";

// Beside a4l, where a staged copy has its libraries; in a build directory, for
// a4l and for acl-camera-probe; and where it is installed.
std::vector<std::string> module_dirs() {
  std::vector<std::string> dirs;
  std::error_code ec;
  const auto exe = std::filesystem::read_symlink("/proc/self/exe", ec);
  if (!ec) {
    const auto at = exe.parent_path();
    dirs.push_back((at / "a4l-lib").string());
    dirs.push_back(at.string());
    dirs.push_back((at / "../svc/camera").lexically_normal().string());
  }
  dirs.emplace_back(ACL_MODULE_DIR);
  return dirs;
}

const acl_camera_module* load(std::string* why) {
  // ACL_CAMERA_MODULE: this file and no other.
  const char* only = std::getenv("ACL_CAMERA_MODULE");
  const std::vector<std::string> files = only != nullptr && *only != '\0'
                                             ? std::vector<std::string>{only}
                                             : module_files(module_dirs());
  *why = "no camera module is installed";
  for (const auto& file : files) {
    // One for another libcamera than the system's does not load: the next.
    void* lib = ::dlopen(file.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (lib == nullptr) {
      const char* e = ::dlerror();
      *why = e != nullptr ? e : file;
      log::i(kTag, "camera module not loaded: {}", *why);
      continue;
    }
    const auto entry = reinterpret_cast<acl_camera_module_entry>(
        ::dlsym(lib, ACL_CAMERA_MODULE_ENTRY));
    const acl_camera_module* m = entry != nullptr ? entry() : nullptr;
    // Never closed: libcamera's threads and its own statics may be about.
    if (m != nullptr && m->abi == ACL_CAMERA_MODULE_ABI)
      return m;
    *why = file + " is of another a4l";
    log::w(kTag, "camera module not used: {}", *why);
  }
  return nullptr;
}

}  // namespace

std::vector<std::string> module_files(const std::vector<std::string>& dirs) {
  constexpr std::string_view kName = "libacl-camera";
  std::vector<std::string> out;
  for (const auto& dir : dirs) {
    std::vector<std::string> here;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end;
         it.increment(ec)) {
      const std::string name = it->path().filename().string();
      if (name.compare(0, kName.size(), kName) == 0 &&
          it->path().extension() == ".so")
        here.push_back(it->path().string());
    }
    std::sort(here.rbegin(), here.rend());
    out.insert(out.end(), here.begin(), here.end());
  }
  return out;
}

const acl_camera_module* module(std::string* why) {
  struct Loaded {
    std::string why;
    const acl_camera_module* m = load(&why);
  };
  static const Loaded& l = *new Loaded();
  if (l.m == nullptr && why != nullptr)
    *why = l.why;
  return l.m;
}

}  // namespace acl::svc::camera
