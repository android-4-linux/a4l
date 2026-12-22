// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code. No GPL-3.0 sources.
//
// A staged runtime directory (tools/stage-runtime.sh, layout 3) as the one
// thing a4l is told: from it a4l works out the ART home, the boot classpath,
// the framework resources, the bionic side, the boot image and the WebView
// APK, which a launcher script otherwise set one variable at a time.
#pragma once

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace acl::runtime {

// The layout this a4l reads.
inline constexpr int kRuntimeDirLayout = 3;

// The architecture name a MANIFEST uses for the machine this a4l was built
// for ("x86_64", "aarch64"); empty for one no runtime is staged for.
std::string_view runtime_dir_host_arch() noexcept;

struct RuntimeDirPlan {
  // Variables and values, in the order to set them.
  std::vector<std::pair<std::string, std::string>> env;
  // To go in front of LD_LIBRARY_PATH: where ART's own libraries are.
  std::string lib_dir;
  // Whether the directory has the fonts tree Android code reads at /system,
  // and where it and the ART home are.
  bool has_system = false;
  std::string system_dir;
  std::string art_dir;
};

// What `dir` gives, for a machine of architecture `arch`. False with `error`
// set when `dir` is not a runtime this a4l can use: no MANIFEST, another
// layout, another architecture, or a file of the layout missing.
bool runtime_dir_plan(const std::string& dir,
                      std::string_view arch,
                      RuntimeDirPlan& plan,
                      std::string& error);

// Put `plan` in the environment. A variable that is already set is left as
// it is, so that one piece can be overridden; `kept` gets the names of those.
// LD_LIBRARY_PATH gets `plan.lib_dir` in front unless it is in it already.
void runtime_dir_apply(const RuntimeDirPlan& plan,
                       std::vector<std::string>* kept = nullptr);

// The runtime's zlib, when it is to be loaded in front of the system's, else
// empty. libopenjdk and libziparchive name zlib's functions without saying
// whose: the loader gives them the first it finds, and the system's libz is
// in the process already (libpng, Mesa). On arm64 the runtime's is the one
// with NEON inflate and the CRC-32 instructions, where a distribution's is
// often plain zlib; on x86_64 the system's (zlib-ng on many) is the faster.
// `mode` is ACL_ZLIB: "runtime" and "system" say which, anything else leaves
// it to the architecture.
std::string runtime_dir_zlib_preload(const RuntimeDirPlan& plan,
                                     std::string_view arch,
                                     const char* mode);

// LD_PRELOAD's value with `lib` in front, and with `lib` taken out again.
std::string preload_with(std::string_view current, std::string_view lib);
std::string preload_without(std::string_view current, std::string_view lib);

}  // namespace acl::runtime
