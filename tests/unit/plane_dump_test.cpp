// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l tests. No GPL-3.0 sources.
#include "runtime/plane_dump.h"

#include <stdlib.h>

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <iterator>

namespace fs = std::filesystem;
using acl::runtime::PlaneDump;

namespace {
struct TempDir {
  fs::path path;
  TempDir() {
    std::string t = (fs::temp_directory_path() / "a4l-pdump-XXXXXX").string();
    REQUIRE(::mkdtemp(t.data()) != nullptr);
    path = t;
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};
std::string slurp(const fs::path& p) {
  std::ifstream f(p, std::ios::binary);
  return {std::istreambuf_iterator<char>(f), {}};
}
}  // namespace

TEST_CASE("no dump without a file", "[plane-dump]") {
  const PlaneDump none(nullptr, nullptr), empty("", "");
  CHECK_FALSE(none.due());
  CHECK_FALSE(none.every_frame());
  CHECK_FALSE(empty.due());
  CHECK_FALSE(none.write({1, 2, 3, 4}, 1, 1));
}

TEST_CASE("a request is taken once, and the window's is left", "[plane-dump]") {
  TempDir d;
  const std::string file = d.path / "frame.ppm", on = d.path / "now";
  const PlaneDump dump(file.c_str(), on.c_str());
  CHECK_FALSE(dump.every_frame());
  CHECK_FALSE(dump.due());
  std::ofstream(on).put('1');
  CHECK_FALSE(dump.due());
  CHECK(fs::exists(on));
  std::ofstream(on + ".plane").put('1');
  CHECK(dump.due());
  CHECK_FALSE(dump.due());
}

TEST_CASE("the frame is written beside the window's", "[plane-dump]") {
  TempDir d;
  const std::string file = d.path / "frame.ppm";
  const PlaneDump dump(file.c_str(), nullptr);
  CHECK(dump.every_frame());
  CHECK(dump.due());
  REQUIRE(dump.write({1, 2, 3, 255, 4, 5, 6, 0}, 2, 1));
  CHECK(slurp(file + ".plane") == std::string("P6\n2 1\n255\n\1\2\3\4\5\6"));
  CHECK_FALSE(fs::exists(file));
  CHECK_FALSE(fs::exists(file + ".plane.part"));
  // Fewer pixels than the size says: nothing is read past the end.
  CHECK_FALSE(dump.write({1, 2, 3, 255}, 2, 1));
}
