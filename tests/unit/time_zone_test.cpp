// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test. No GPL-3.0 sources.
#include "runtime/time_zone.h"

#include <catch2/catch_test_macros.hpp>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;
using acl::runtime::host_time_zone;

namespace {

struct TempDir {
  fs::path path;
  TempDir() {
    std::string tmpl = (fs::temp_directory_path() / "a4l-tz-XXXXXX").string();
    path = ::mkdtemp(tmpl.data());
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

void write(const fs::path& p, const std::string& text) {
  std::ofstream(p) << text;
}

}  // namespace

TEST_CASE("time zone: TZ wins, without its leading colon", "[time_zone]") {
  TempDir d;
  write(d.path / "timezone", "Europe/Berlin\n");
  CHECK(host_time_zone("Asia/Tokyo", (d.path / "timezone").string(),
                       (d.path / "localtime").string()) == "Asia/Tokyo");
  CHECK(host_time_zone(":Asia/Tokyo", (d.path / "timezone").string(),
                       (d.path / "localtime").string()) == "Asia/Tokyo");
  // A POSIX rule is passed on as it is; bionic and glibc both read those.
  CHECK(host_time_zone("PST8PDT", "/nonexistent", "/nonexistent") == "PST8PDT");
}

TEST_CASE("time zone: /etc/timezone, then the /etc/localtime link",
          "[time_zone]") {
  TempDir d;
  const auto tzfile = (d.path / "timezone").string();
  const auto link = d.path / "localtime";
  fs::create_symlink("/usr/share/zoneinfo/America/Los_Angeles", link);

  write(tzfile, "  Europe/Berlin \n");
  CHECK(host_time_zone(nullptr, tzfile, link.string()) == "Europe/Berlin");
  CHECK(host_time_zone("", tzfile, link.string()) == "Europe/Berlin");

  // Fedora has no /etc/timezone: the link names the zone.
  CHECK(host_time_zone(nullptr, "/nonexistent", link.string()) ==
        "America/Los_Angeles");

  // Not a zone ID in the file: the link is next.
  write(tzfile, "../../etc/passwd\n");
  CHECK(host_time_zone(nullptr, tzfile, link.string()) ==
        "America/Los_Angeles");
}

TEST_CASE("time zone: link forms", "[time_zone]") {
  TempDir d;
  const auto link = d.path / "localtime";
  fs::create_symlink("../usr/share/zoneinfo/posix/Asia/Tokyo", link);
  CHECK(host_time_zone(nullptr, "/nonexistent", link.string()) == "Asia/Tokyo");

  const auto plain = d.path / "plain";
  write(plain, "TZif");  // a copy of the zone file, not a link: nothing to read
  CHECK(host_time_zone(nullptr, "/nonexistent", plain.string()).empty());

  const auto elsewhere = d.path / "elsewhere";
  fs::create_symlink("/opt/zones/UTC", elsewhere);
  CHECK(host_time_zone(nullptr, "/nonexistent", elsewhere.string()).empty());
}
