// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test code. No GPL-3.0 sources.
#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include <sys/stat.h>
#include <unistd.h>

#include "broker/broker.h"
#include "broker/uid_registry.h"

using acl::broker::UidRegistry;
using acl::broker::valid_package;

namespace {

std::filesystem::path scratch() {
  const auto d = std::filesystem::temp_directory_path() /
                 ("a4l-broker-test-" + std::to_string(::getpid()));
  std::filesystem::remove_all(d);
  return d;
}

std::string read_all(const std::filesystem::path& p) {
  std::ifstream in(p);
  std::stringstream s;
  s << in.rdbuf();
  return s.str();
}

}  // namespace

TEST_CASE("broker: package names it keeps", "[broker]") {
  CHECK(valid_package("com.example.app"));
  CHECK(valid_package("org.acl.blink_2"));
  CHECK_FALSE(valid_package(""));
  CHECK_FALSE(valid_package("../etc/passwd"));
  CHECK_FALSE(valid_package("a b"));
  CHECK_FALSE(valid_package("com.example\napp 10001"));
  CHECK_FALSE(valid_package(std::string(256, 'a')));
  CHECK(valid_package(std::string(255, 'a')));
}

TEST_CASE("broker: a package keeps its uid", "[broker]") {
  const auto dir = scratch();
  const auto file = dir / "a4l" / "uids";
  {
    UidRegistry r(file.string());
    REQUIRE(r.load());  // no file yet; its directories are made
    CHECK(r.uid_for("com.example.a") == 10001);
    CHECK(r.uid_for("com.example.b") == 10002);
    CHECK(r.uid_for("com.example.a") == 10001);
    CHECK(r.uid_for("bad name") == 0);
  }
  struct stat st{};
  REQUIRE(::stat(file.c_str(), &st) == 0);
  CHECK((st.st_mode & 077) == 0);
  REQUIRE(::stat(file.parent_path().c_str(), &st) == 0);
  CHECK((st.st_mode & 077) == 0);
  CHECK(read_all(file) == "com.example.a 10001\ncom.example.b 10002\n");
  {
    UidRegistry again(file.string());
    REQUIRE(again.load());
    CHECK(again.uid_for("com.example.b") == 10002);
    CHECK(again.uid_for("com.example.c") == 10003);
  }
  std::filesystem::remove_all(dir);
}

TEST_CASE("broker: lines that do not parse are skipped", "[broker]") {
  const auto dir = scratch();
  std::filesystem::create_directories(dir);
  const auto file = dir / "uids";
  std::ofstream(file) << "com.example.a 10005\n"
                      << "garbage\n"
                      << "com.example.b 9999\n"     // below the range
                      << "com.example.c 10005\n"    // uid taken
                      << "com.example.a 10006\n"    // package seen
                      << "com.example.d 10007 x\n"  // more fields
                      << "../x 10008\n";
  UidRegistry r(file.string());
  REQUIRE(r.load());
  CHECK(r.size() == 1);
  CHECK(r.uid_for("com.example.a") == 10005);
  // A new uid comes after the highest kept, never one that was given.
  CHECK(r.uid_for("com.example.b") == 10006);
  std::filesystem::remove_all(dir);
}
