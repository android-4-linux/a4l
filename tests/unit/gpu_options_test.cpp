// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test. No GPL-3.0 sources.
#include "runtime/gpu_options.h"

#include <catch2/catch_test_macros.hpp>

#include <stdlib.h>

#include <filesystem>
#include <string>

namespace fs = std::filesystem;
using acl::runtime::panfrost_debug;

namespace {

// A /sys/class/drm with one node, of `driver`.
struct Drm {
  fs::path dir;
  Drm(const std::string& node, const std::string& driver) {
    std::string tmpl = (fs::temp_directory_path() / "a4l-drm-XXXXXX").string();
    dir = ::mkdtemp(tmpl.data());
    fs::create_directories(dir / node / "device");
    if (!driver.empty())
      fs::create_symlink("../../../../bus/platform/drivers/" + driver,
                         dir / node / "device/driver");
  }
  ~Drm() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
};

}  // namespace

TEST_CASE("panfrost_debug: compressed textures are off on Panfrost only") {
  CHECK(panfrost_debug(Drm("renderD128", "panfrost").dir, nullptr) == "noafbc");
  CHECK(panfrost_debug(Drm("renderD129", "panfrost").dir, nullptr) == "noafbc");
  CHECK(panfrost_debug(Drm("renderD128", "amdgpu").dir, nullptr).empty());
  CHECK(panfrost_debug(Drm("card0", "panfrost").dir, nullptr).empty());
  CHECK(panfrost_debug(Drm("renderD128", "").dir, nullptr).empty());
  CHECK(panfrost_debug("/nonexistent", nullptr).empty());
}

TEST_CASE("panfrost_debug: a value that is set is kept") {
  const Drm drm("renderD128", "panfrost");
  CHECK(panfrost_debug(drm.dir, "perf").empty());
  CHECK(panfrost_debug(drm.dir, "").empty());
}
