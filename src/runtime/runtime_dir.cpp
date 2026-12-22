// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code. No GPL-3.0 sources.
#include "runtime/runtime_dir.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <system_error>

namespace acl::runtime {
namespace {

namespace fs = std::filesystem;

bool is_file(const std::string& p) {
  std::error_code ec;
  return fs::is_regular_file(p, ec);
}

// MANIFEST is key=value a line. A file that is not that reads as empty.
std::map<std::string, std::string> read_manifest(const std::string& path) {
  std::map<std::string, std::string> out;
  std::ifstream in(path);
  std::string line;
  // Bounded: a manifest is a dozen short lines, and the path is the user's.
  for (int n = 0; n < 256 && std::getline(in, line); ++n) {
    if (line.size() > 4096)
      continue;
    const std::size_t eq = line.find('=');
    if (eq == std::string::npos || eq == 0)
      continue;
    out.emplace(line.substr(0, eq), line.substr(eq + 1));
  }
  return out;
}

}  // namespace

std::string_view runtime_dir_host_arch() noexcept {
#if defined(__x86_64__)
  return "x86_64";
#elif defined(__aarch64__)
  return "aarch64";
#else
  return {};
#endif
}

bool runtime_dir_plan(const std::string& dir_in,
                      std::string_view arch,
                      RuntimeDirPlan& plan,
                      std::string& error) {
  plan = {};
  std::error_code ec;
  const fs::path abs = fs::absolute(dir_in, ec);
  if (ec || !fs::is_directory(abs, ec)) {
    error = dir_in + " is not a directory";
    return false;
  }
  const std::string dir = abs.lexically_normal().string();
  const std::string manifest_path = dir + "/MANIFEST";
  if (!is_file(manifest_path)) {
    error = dir +
            " has no MANIFEST: not a runtime staged by "
            "tools/stage-runtime.sh";
    return false;
  }
  const auto manifest = read_manifest(manifest_path);
  const auto get = [&](const char* key) -> std::string {
    const auto it = manifest.find(key);
    return it == manifest.end() ? std::string() : it->second;
  };
  if (get("layout") != std::to_string(kRuntimeDirLayout)) {
    error = dir + " is layout '" + get("layout") + "'; this a4l reads layout " +
            std::to_string(kRuntimeDirLayout) + ". Stage it again.";
    return false;
  }
  if (arch.empty() || get("arch") != arch) {
    error = dir + " is staged for '" + get("arch") + "', and this a4l is " +
            (arch.empty() ? std::string("for a machine with none")
                          : std::string(arch));
    return false;
  }

  const std::string art = dir + "/art";
  const std::string fw = dir + "/fw";
  // The boot classpath, in the order a boot image is built for
  // (tools/stage-runtime.sh): the framework jars that are there, then a4l's.
  std::string bcp;
  for (const char* m :
       {"framework-minus-apex", "framework-graphics", "ext", "telephony-common",
        "voip-common", "ims-common", "framework-mediaprovider"}) {
    const std::string jar = fw + "/bcp/" + m + ".jar";
    if (is_file(jar))
      bcp += jar + ":";
  }
  bcp += fw + "/aclshims.jar";

  for (const std::string& need :
       {art + "/lib64/libart.so", fw + "/bcp/framework-minus-apex.jar",
        fw + "/aclshims.jar", fw + "/hostboot.jar",
        fw + "/framework-res.apk"}) {
    if (!is_file(need)) {
      error = dir + " has no " + need.substr(dir.size() + 1) +
              ": not a whole runtime (tools/stage-runtime.sh --check)";
      return false;
    }
  }

  auto& env = plan.env;
  env.emplace_back("ACL_ART_HOME", art);
  env.emplace_back("ACL_ART_BOOTCLASSPATH", bcp);
  env.emplace_back("ACL_ART_NATIVE", "1");
  env.emplace_back("ACL_ART_HOST_BOOTSTRAP", fw + "/hostboot.jar");
  env.emplace_back("ACL_ART_FRAMEWORK_RES", fw + "/framework-res.apk");
  // Shared libraries an app may ask for with <uses-library>, as <name>.jar.
  env.emplace_back("ACL_SHARED_LIBS", fw + "/lib");
  if (is_file(fw + "/Roboto-Regular.ttf"))
    env.emplace_back("ACL_GRAPHICS_FONT", fw + "/Roboto-Regular.ttf");
  if (is_file(art + "/lib64/libacl_graphics_jni.so"))
    env.emplace_back("ACL_ART_GRAPHICS_LIB",
                     art + "/lib64/libacl_graphics_jni.so");
  if (is_file(art + "/lib64/libacl_gles_jni.so"))
    env.emplace_back("ACL_ART_GLES_LIB", art + "/lib64/libacl_gles_jni.so");
  // The image is named without its instruction-set directory, as ART wants.
  const std::string isa = arch == "aarch64" ? "arm64" : std::string(arch);
  // ACL_USE_BOOT_IMAGE=0 runs without it, as for tools/run-apk.sh.
  const char* use_image = std::getenv("ACL_USE_BOOT_IMAGE");
  const bool no_image = use_image != nullptr && std::string(use_image) == "0";
  if (!no_image && is_file(fw + "/" + isa + "/boot.art"))
    env.emplace_back("ACL_ART_BOOT_IMAGE", fw + "/boot.art");
  if (is_file(dir + "/bionic/linker64")) {
    env.emplace_back("ACL_BIONIC_LINKER", dir + "/bionic/linker64");
    env.emplace_back("ACL_BIONIC_SYSROOT", dir + "/bionic/bionic");
    env.emplace_back("ACL_BIONIC_STUB", dir + "/bionic/stub");
  }
  if (is_file(dir + "/webview/webview.apk"))
    env.emplace_back("ACL_WEBVIEW_APK", dir + "/webview/webview.apk");
  plan.lib_dir = art + "/lib64";
  plan.has_system = is_file(dir + "/system/etc/fonts.xml");
  plan.system_dir = dir + "/system";
  plan.art_dir = art;
  return true;
}

void runtime_dir_apply(const RuntimeDirPlan& plan,
                       std::vector<std::string>* kept) {
  for (const auto& [name, value] : plan.env) {
    const char* cur = std::getenv(name.c_str());
    if (cur != nullptr && *cur != '\0') {
      if (kept != nullptr)
        kept->push_back(name);
      continue;
    }
    ::setenv(name.c_str(), value.c_str(), 1);
  }
  if (plan.lib_dir.empty())
    return;
  const char* cur = std::getenv("LD_LIBRARY_PATH");
  const std::string path = cur != nullptr ? cur : "";
  if ((":" + path + ":").find(":" + plan.lib_dir + ":") != std::string::npos)
    return;
  ::setenv("LD_LIBRARY_PATH",
           (path.empty() ? plan.lib_dir : plan.lib_dir + ":" + path).c_str(),
           1);
}

std::string runtime_dir_zlib_preload(const RuntimeDirPlan& plan,
                                     std::string_view arch,
                                     const char* mode) {
  const std::string_view m = mode != nullptr ? mode : "";
  if (plan.lib_dir.empty() || m == "system")
    return {};
  if (m != "runtime" && arch != "aarch64")
    return {};
  std::string lib = plan.lib_dir + "/libz-host.so";
  std::error_code ec;
  if (!std::filesystem::is_regular_file(lib, ec))
    return {};
  return lib;
}

// The loader takes spaces and colons between LD_PRELOAD's entries.
std::string preload_with(std::string_view current, std::string_view lib) {
  std::string out(lib);
  if (!current.empty()) {
    out += ':';
    out += current;
  }
  return out;
}

std::string preload_without(std::string_view current, std::string_view lib) {
  std::string out;
  size_t at = 0;
  while (at <= current.size()) {
    size_t end = current.find_first_of(": ", at);
    if (end == std::string_view::npos)
      end = current.size();
    const std::string_view one = current.substr(at, end - at);
    if (!one.empty() && one != lib) {
      if (!out.empty())
        out += ':';
      out += one;
    }
    at = end + 1;
  }
  return out;
}

}  // namespace acl::runtime
