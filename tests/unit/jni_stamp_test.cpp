// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test. No GPL-3.0 sources.
#include "runtime/jni_stamp.h"

#include <catch2/catch_test_macros.hpp>

#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;
using acl::runtime::jni_stamp_expected;
using acl::runtime::jni_stamp_is_valid;
using acl::runtime::jni_stamp_judge;
using acl::runtime::jni_stamp_read_file;
using acl::runtime::JniStampVerdict;

namespace {

const std::string kHexA(64, 'a');
const std::string kHexB =
    "0123456789abcdef0123456789abcdef"
    "0123456789abcdef0123456789abcdef";

struct TempFile {
  fs::path path;
  explicit TempFile(const std::string& bytes) {
    std::string tmpl =
        (fs::temp_directory_path() / "a4l-stamp-XXXXXX").string();
    const int fd = ::mkstemp(tmpl.data());
    REQUIRE(fd >= 0);
    ::close(fd);
    path = tmpl;
    std::ofstream(path, std::ios::binary) << bytes;
  }
  ~TempFile() {
    std::error_code ec;
    fs::remove(path, ec);
  }
};

}  // namespace

TEST_CASE("a JNI stamp is 64 lower-case hex digits", "[jni-stamp]") {
  CHECK(jni_stamp_is_valid(kHexA));
  CHECK(jni_stamp_is_valid(kHexB));
  CHECK_FALSE(jni_stamp_is_valid(""));
  CHECK_FALSE(jni_stamp_is_valid(kHexA.substr(1)));
  CHECK_FALSE(jni_stamp_is_valid(kHexA + "a"));
  CHECK_FALSE(jni_stamp_is_valid(std::string(64, 'A')));  // upper case
  std::string escape = kHexA;
  escape[10] = '\x1b';  // what a log line must not carry
  CHECK_FALSE(jni_stamp_is_valid(escape));
}

TEST_CASE("this a4l expects a stamp of each library", "[jni-stamp]") {
  CHECK(jni_stamp_is_valid(jni_stamp_expected("graphics")));
  CHECK(jni_stamp_is_valid(jni_stamp_expected("gles")));
  CHECK(jni_stamp_expected("graphics") != jni_stamp_expected("gles"));
  CHECK(jni_stamp_expected("other").empty());
}

TEST_CASE("a loaded library's stamp is judged against a4l's", "[jni-stamp]") {
  const std::string mine(jni_stamp_expected("graphics"));
  CHECK(jni_stamp_judge("graphics", mine.c_str()) == JniStampVerdict::Match);
  CHECK(jni_stamp_judge("graphics", kHexA.c_str()) ==
        JniStampVerdict::Mismatch);
  // The other library's stamp is not this one's.
  CHECK(jni_stamp_judge("gles", mine.c_str()) == JniStampVerdict::Mismatch);
  // No function, or one that returns something that is not a stamp.
  CHECK(jni_stamp_judge("graphics", nullptr) == JniStampVerdict::Unstamped);
  CHECK(jni_stamp_judge("graphics", "") == JniStampVerdict::Unstamped);
  CHECK(jni_stamp_judge("graphics", "not a stamp") ==
        JniStampVerdict::Unstamped);
  const std::string longer = mine + "00";
  CHECK(jni_stamp_judge("graphics", longer.c_str()) ==
        JniStampVerdict::Unstamped);
}

TEST_CASE("a stamp is read out of a file without loading it", "[jni-stamp]") {
  SECTION("in the middle of other bytes") {
    const TempFile f(std::string(5000, '\0') + "A4L_JNI_STAMP:gles:" + kHexB +
                     std::string(100, '\x7f'));
    const auto got = jni_stamp_read_file(f.path.string());
    REQUIRE(got.has_value());
    CHECK(got->kind == "gles");
    CHECK(got->stamp == kHexB);
  }
  SECTION("across the reader's block boundary") {
    // The reader takes 64 KiB at a time; put the marker over each seam.
    for (const std::size_t before :
         {std::size_t{65536 - 10}, std::size_t{65536 + 80 - 3},
          std::size_t{2 * 65536 - 1}}) {
      const TempFile f(std::string(before, 'x') +
                       "A4L_JNI_STAMP:graphics:" + kHexA + "tail");
      const auto got = jni_stamp_read_file(f.path.string());
      REQUIRE(got.has_value());
      CHECK(got->kind == "graphics");
      CHECK(got->stamp == kHexA);
    }
  }
  SECTION("a malformed marker is passed over for a good one") {
    const TempFile f("A4L_JNI_STAMP:graphics:tooshort A4L_JNI_STAMP:BAD:" +
                     kHexA + " A4L_JNI_STAMP:graphics:" + kHexB);
    const auto got = jni_stamp_read_file(f.path.string());
    REQUIRE(got.has_value());
    CHECK(got->stamp == kHexB);
  }
  SECTION("none") {
    const TempFile plain(std::string(200000, 'y'));
    CHECK_FALSE(jni_stamp_read_file(plain.path.string()).has_value());
    const TempFile cut("A4L_JNI_STAMP:graphics:" + kHexA.substr(0, 40));
    CHECK_FALSE(jni_stamp_read_file(cut.path.string()).has_value());
    const TempFile empty("");
    CHECK_FALSE(jni_stamp_read_file(empty.path.string()).has_value());
    CHECK_FALSE(jni_stamp_read_file("/nonexistent/a4l/lib.so").has_value());
  }
}
