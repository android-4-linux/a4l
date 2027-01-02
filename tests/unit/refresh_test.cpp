// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test. No GPL-3.0 sources.

#include <catch2/catch_test_macros.hpp>

#include <stdlib.h>
#include <filesystem>
#include <fstream>
#include <string>

#include "broker/refresh.h"

namespace {

namespace fs = std::filesystem;
using namespace acl::broker;

struct Dir {
  Dir() {
    std::string name =
        (fs::temp_directory_path() / "a4l-refresh-XXXXXX").string();
    REQUIRE(::mkdtemp(name.data()) != nullptr);
    path = name;
  }
  ~Dir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
  Dir(const Dir&) = delete;
  Dir& operator=(const Dir&) = delete;
  void put(const std::string& name, const std::string& text) const {
    fs::create_directories((path / name).parent_path());
    std::ofstream(path / name, std::ios::trunc) << text;
  }
  fs::path path;
};

}  // namespace

TEST_CASE("the runtime's key follows its class path jar and boot image",
          "[refresh]") {
  const Dir d;
  d.put("hostboot.jar", "one");
  d.put("x86_64/boot.art", "image");
  d.put("x86_64/boot-framework.art", "more");
  const auto key = [&] {
    return runtime_key((d.path / "boot.art").string(),
                       (d.path / "hostboot.jar").string(), "x86_64");
  };
  const std::string first = key();
  CHECK(first.size() == 16);
  // The same content again, as a copy of a runtime has: the same key.
  d.put("hostboot.jar", "one");
  CHECK(key() == first);
  d.put("hostboot.jar", "two");
  const std::string second = key();
  CHECK(second != first);
  d.put("x86_64/boot-framework.art", "other");
  CHECK(key() != second);
  fs::remove_all(d.path / "x86_64");
  CHECK(key().empty());
}

TEST_CASE("a code note is read as it was written", "[refresh]") {
  const Dir d;
  const std::string path = (d.path / "base.key").string();
  CHECK(read_code_note(path).key.empty());
  REQUIRE(write_code_note(path, {"0123456789abcdef", "speed"}));
  CHECK(read_code_note(path).key == "0123456789abcdef");
  CHECK(read_code_note(path).filter == "speed");
}

TEST_CASE("on battery: a system battery that discharges", "[refresh]") {
  const Dir d;
  const std::string dir = d.path.string();
  CHECK_FALSE(on_battery(dir));  // a desktop
  CHECK_FALSE(on_battery(dir + "/none"));
  d.put("usb/type", "USB\n");
  d.put("battery/type", "Battery\n");
  for (const char* s : {"Charging\n", "Full\n", "Not charging\n"}) {
    d.put("battery/status", s);
    CHECK_FALSE(on_battery(dir));
  }
  d.put("battery/status", "Discharging\n");
  CHECK(on_battery(dir));
  d.put("battery/scope", "Device\n");  // a mouse's
  CHECK_FALSE(on_battery(dir));
}

TEST_CASE("which launcher entries are written again", "[refresh]") {
  const Dir d;
  const std::string data = d.path.string();
  const std::string app = "applications/com.a.b.desktop";
  const std::string png = "icons/hicolor/256x256/apps/com.a.b.png";
  const std::string mark = "Categories=Utility;\nX-A4L-Package=com.a.b\n";
  const auto repair = [&] { return entry_needs_repair(data, "com.a.b"); };
  CHECK(repair());
  d.put(app, "Exec=/bin/sh open com.a.b\nIcon=com.a.b\n" + mark);
  CHECK(repair());  // no icon file
  d.put(png, "png");
  CHECK_FALSE(repair());
  d.put(app, "Exec=\"/bin/sh\" \"open\"\nIcon=com.a.b\n" + mark);
  CHECK_FALSE(repair());
  d.put(app, "Exec=/bin/sh open com.a.b\n" + mark);
  CHECK(repair());  // no Icon line
  d.put(app,
        "Exec=/bin/sh open com.a.b\nIcon=com.a.b\nX-A4L-Package=com.a.b\n");
  CHECK(repair());  // no Categories
  d.put(app, "Exec=/no/such/a4l open com.a.b\nIcon=com.a.b\n" + mark);
  CHECK(repair());
  d.put(app, "Exec=/no/such/a4l open com.a.b\n");
  CHECK_FALSE(repair());  // not a4l's
}
