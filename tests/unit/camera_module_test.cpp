// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test. No GPL-3.0 sources.
//
// svc/camera: which camera modules a4l tries, and in which order.

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <unistd.h>

#include "svc/camera/source.h"

using acl::svc::camera::module_files;
namespace fs = std::filesystem;

TEST_CASE("camera modules: a folder's own first, and the newest name in it",
          "[camera]") {
  const fs::path at = fs::temp_directory_path() /
                      ("a4l-camera-module-" + std::to_string(::getpid()));
  const fs::path beside = at / "beside";
  const fs::path installed = at / "installed";
  fs::create_directories(beside);
  fs::create_directories(installed);
  for (const char* name :
       {"libacl-camera-0.7.so", "libacl-camera-0.8.so", "libsdbus-c++.so.2",
        "libacl-camera-0.8.so.bak", "libcamera.so"})
    std::ofstream(beside / name).put('x');
  std::ofstream(installed / "libacl-camera.so").put('x');

  const std::vector<std::string> files = module_files(
      {beside.string(), (at / "not there").string(), installed.string()});
  fs::remove_all(at);
  CHECK(files ==
        std::vector<std::string>{(beside / "libacl-camera-0.8.so").string(),
                                 (beside / "libacl-camera-0.7.so").string(),
                                 (installed / "libacl-camera.so").string()});
}
