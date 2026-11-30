// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test. No GPL-3.0 sources.
#include "runtime/time_zone.h"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using acl::runtime::host_time_zone;
using acl::runtime::watch_host_time_zone;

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

TEST_CASE("time zone: the /etc/localtime link, then /etc/timezone",
          "[time_zone]") {
  TempDir d;
  const auto tzfile = (d.path / "timezone").string();
  const auto link = d.path / "localtime";
  fs::create_symlink("/usr/share/zoneinfo/America/Los_Angeles", link);

  // The two disagree (a stale /etc/timezone, as on a Pi 5): the link wins.
  write(tzfile, "Europe/London\n");
  CHECK(host_time_zone(nullptr, tzfile, link.string()) ==
        "America/Los_Angeles");
  CHECK(host_time_zone("", tzfile, link.string()) == "America/Los_Angeles");

  // Fedora has no /etc/timezone: the link names the zone.
  CHECK(host_time_zone(nullptr, "/nonexistent", link.string()) ==
        "America/Los_Angeles");

  // /etc/localtime a copy of the zone file, not a link: /etc/timezone says.
  const auto copy = d.path / "copy";
  write(copy, "TZif");
  write(tzfile, "  Europe/Berlin \n");
  CHECK(host_time_zone(nullptr, tzfile, copy.string()) == "Europe/Berlin");

  // Not a zone ID in the file, and no link: nothing.
  write(tzfile, "../../etc/passwd\n");
  CHECK(host_time_zone(nullptr, tzfile, copy.string()).empty());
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

namespace {

// What the watcher reported, shared with its thread, which outlives the test.
struct Seen {
  std::mutex m;
  std::condition_variable cv;
  std::vector<std::string> zones;

  std::vector<std::string> wait_for(std::size_t n, int seconds = 5) {
    std::unique_lock<std::mutex> lock(m);
    cv.wait_for(lock, std::chrono::seconds(seconds),
                [&] { return zones.size() >= n; });
    return zones;
  }
};

// The link replaced the way timedatectl does it: a new link renamed over it.
void relink(const fs::path& link, const std::string& zone) {
  const fs::path next = link.string() + ".new";
  fs::create_symlink("/usr/share/zoneinfo/" + zone, next);
  fs::rename(next, link);
}

}  // namespace

TEST_CASE("time zone: the watcher sees the link change", "[time_zone]") {
  TempDir d;
  const auto link = d.path / "localtime";
  fs::create_symlink("/usr/share/zoneinfo/Asia/Tokyo", link);
  ::setenv("ACL_TZ_LOCALTIME_PATH", link.c_str(), 1);
  ::setenv("ACL_TZ_FILE_PATH", (d.path / "timezone").c_str(), 1);
  auto seen = std::make_shared<Seen>();
  const bool watching =
      watch_host_time_zone("Asia/Tokyo", [seen](const std::string& zone) {
        {
          std::lock_guard<std::mutex> lock(seen->m);
          seen->zones.push_back(zone);
        }
        seen->cv.notify_all();
      });
  ::unsetenv("ACL_TZ_LOCALTIME_PATH");  // the watcher has its paths by now
  ::unsetenv("ACL_TZ_FILE_PATH");
  REQUIRE(watching);

  write(d.path / "other", "another file in the directory: not a change\n");
  relink(link, "Asia/Kolkata");
  CHECK(seen->wait_for(1) == std::vector<std::string>{"Asia/Kolkata"});

  // Linked again to the zone it names: no second call. Then another zone: one.
  relink(link, "Asia/Kolkata");
  relink(link, "Europe/Berlin");
  CHECK(seen->wait_for(2) ==
        std::vector<std::string>{"Asia/Kolkata", "Europe/Berlin"});

  // A /etc/timezone written while the link names the zone: the link still wins.
  write(d.path / "timezone", "America/New_York\n");
  CHECK(seen->wait_for(3, 1) ==
        std::vector<std::string>{"Asia/Kolkata", "Europe/Berlin"});
}
