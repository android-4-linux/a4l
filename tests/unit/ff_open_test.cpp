// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test. No GPL-3.0 sources.
//
// media::ff_open takes an FFmpeg library only at the major a4l was built
// against. Run against the host's own libavutil: the test asks for its real
// major and for one that no release has, so ff_open finds no soname and falls
// back to the unversioned -dev symlink and must refuse what it finds there.
// SKIPs on a host without libavutil's -dev symlink.

#include <catch2/catch_test_macros.hpp>

#include <dlfcn.h>

#include "acl_config.h"
#include "media/ff_dispatch.h"
#include "media/ff_open.h"

#include <string>

TEST_CASE("ff_open refuses an FFmpeg library of another major", "[media]") {
  void* any = ::dlopen("libavutil.so", RTLD_NOW | RTLD_LOCAL);
  if (any == nullptr)
    SKIP("no libavutil.so on this host");
  using VersionFn = unsigned (*)();
  const auto version =
      reinterpret_cast<VersionFn>(::dlsym(any, "avutil_version"));
  REQUIRE(version != nullptr);
  const int major = static_cast<int>(version() >> 16);

  void* same =
      acl::media::ff_open("test", "libavutil.so", major, "avutil_version");
  CHECK(same != nullptr);
  CHECK(acl::media::ff_open("test", "libavutil.so", major + 100,
                            "avutil_version") == nullptr);
  CHECK(acl::media::ff_open("test", "libavutil.so", major,
                            "no_such_version_fn") == nullptr);
  if (same != nullptr)
    ::dlclose(same);
  ::dlclose(any);
}

#if ACL_HAVE_FFMPEG
TEST_CASE("find_ffmpeg gives an installed major a4l was built for", "[media]") {
  const int major = acl::media::find_ffmpeg(0);
  if (major == 0)
    SKIP("no FFmpeg this build fits on this host");
  const std::string lib = "libavcodec.so." + std::to_string(major);
  void* h = ::dlopen(lib.c_str(), RTLD_NOW | RTLD_LOCAL | RTLD_NOLOAD);
  CHECK(h != nullptr);
  if (h != nullptr)
    ::dlclose(h);

  // Asked for by number, it is the same one; one a4l has no build for is not
  // replaced by another.
  CHECK(acl::media::find_ffmpeg(major) == major);
  CHECK(acl::media::find_ffmpeg(57) == 0);
}
#endif
