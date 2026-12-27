// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test code. No GPL-3.0 sources.
#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <string>

#include <unistd.h>

#include "svc/power/backlight.h"

using acl::power::android_to_backlight;
using acl::power::backlight_to_android;
using acl::power::find_backlight;
using acl::power::read_backlight;

namespace {

// A backlight class directory under `root`, as the kernel lays one out.
void make_device(const std::filesystem::path& root,
                 const std::string& name,
                 const std::string& type,
                 int max,
                 int brightness,
                 int actual = -1) {
  const std::filesystem::path d = root / name;
  std::filesystem::create_directories(d);
  std::ofstream(d / "type") << type << "\n";
  std::ofstream(d / "max_brightness") << max << "\n";
  std::ofstream(d / "brightness") << brightness << "\n";
  if (actual >= 0)
    std::ofstream(d / "actual_brightness") << actual << "\n";
}

struct TempDir {
  std::filesystem::path path;
  TempDir() {
    path = std::filesystem::temp_directory_path() /
           ("a4l-backlight-" + std::to_string(::getpid()));
    std::filesystem::remove_all(path);
    std::filesystem::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

}  // namespace

TEST_CASE("a backlight level maps to Android's 0-255 and back",
          "[svc][power]") {
  CHECK(backlight_to_android(0, 255) == 0);
  CHECK(backlight_to_android(255, 255) == 255);
  CHECK(backlight_to_android(500, 1000) == 128);
  CHECK(backlight_to_android(5, 10) == 128);
  CHECK(backlight_to_android(2000, 1000) == 255);  // clamped
  CHECK(backlight_to_android(-3, 1000) == 0);
  CHECK(backlight_to_android(10, 0) == 0);  // no steps
  CHECK(android_to_backlight(102, 255) == 102);
  CHECK(android_to_backlight(1, 51) == 1);  // lit, where rounding gives 0
  CHECK(android_to_backlight(255, 1000) == 1000);
  CHECK(android_to_backlight(128, 10) == 5);
  CHECK(android_to_backlight(300, 1000) == 1000);  // clamped
  CHECK(android_to_backlight(0, 1000) == 0);
}

TEST_CASE("the backlight is chosen by type, as the kernel says to",
          "[svc][power]") {
  TempDir t;
  CHECK_FALSE(find_backlight(t.path).has_value());  // none
  CHECK_FALSE(find_backlight(t.path / "missing").has_value());

  make_device(t.path, "zz_raw", "raw", 1000, 400);
  make_device(t.path, "dead", "firmware", 0, 0);  // no steps: left out
  auto b = find_backlight(t.path);
  REQUIRE(b.has_value());
  CHECK(b->name == "zz_raw");
  CHECK(read_backlight(*b) == 102);  // brightness, with no actual_brightness

  make_device(t.path, "panel", "platform", 255, 10, 200);
  b = find_backlight(t.path);
  REQUIRE(b.has_value());
  CHECK(b->name == "panel");
  CHECK(read_backlight(*b) == 200);  // actual_brightness first

  make_device(t.path, "acpi_video0", "firmware", 10, 5);
  b = find_backlight(t.path);
  REQUIRE(b.has_value());
  CHECK(b->name == "acpi_video0");
  CHECK(b->max == 10);
  CHECK(read_backlight(*b) == 128);

  // Written on Android's scale, read back on it.
  using acl::power::write_backlight;
  CHECK(write_backlight(*b, 255));
  CHECK(read_backlight(*b) == 255);
  std::ifstream in(t.path / "acpi_video0" / "brightness");
  int raw = -1;
  in >> raw;
  CHECK(raw == 10);
  CHECK_FALSE(write_backlight({"gone", t.path / "gone", 10}, 128));

  // Only a sysfs attribute is watched: a regular file is always ready to read,
  // and a poll on it would never block.
  using acl::power::watch_backlight;
  int calls = 0;
  CHECK_FALSE(watch_backlight(*b, [&](int) { ++calls; }));
  CHECK(calls == 0);
}
