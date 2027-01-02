// SPDX-License-Identifier: Apache-2.0
// Provenance: FFmpeg public API (the sonames of its releases, and
// avcodec_version()); dlopen(3). No GPL-3.0 sources.
#include "media/ff_dispatch.h"

#include <dlfcn.h>

#include <cstdio>
#include <cstdlib>
#include <string>

#include "log/log.h"

namespace acl::media {
namespace {

constexpr const char* kTag = "acl.media.ffmpeg";

// FFmpeg 4 to 9: the two libraries that need all the others.
struct Release {
  int codec;
  int format;
};
constexpr Release kReleases[] = {{58, 58}, {59, 59}, {60, 60},
                                 {61, 61}, {62, 62}, {63, 63}};

// Whether the libraries of this major load. They are needed next, so the
// handles are kept.
bool installed(int major) {
  for (const Release& r : kReleases) {
    if (r.codec != major)
      continue;
    char codec[32];
    char format[32];
    std::snprintf(codec, sizeof(codec), "libavcodec.so.%d", r.codec);
    std::snprintf(format, sizeof(format), "libavformat.so.%d", r.format);
    return ::dlopen(codec, RTLD_NOW | RTLD_LOCAL) != nullptr &&
           ::dlopen(format, RTLD_NOW | RTLD_LOCAL) != nullptr;
  }
  return false;
}

#define ACL_FF_ITEM(n, ...) n,
constexpr int kBuilt[] = {ACL_FF_EACH(ACL_FF_ITEM) 0};
#undef ACL_FF_ITEM

// A system whose libraries carry no major in their names.
int unversioned() {
  void* h = ::dlopen("libavcodec.so", RTLD_NOW | RTLD_LOCAL);
  if (h == nullptr)
    return 0;
  using VersionFn = unsigned (*)();
  const auto version =
      reinterpret_cast<VersionFn>(::dlsym(h, "avcodec_version"));
  return version != nullptr ? static_cast<int>(version() >> 16) : 0;
}

}  // namespace

int find_ffmpeg(int only) {
  std::string built;
  for (const int n : kBuilt) {
    if (n == 0)
      break;
    built += (built.empty() ? "" : ", ") + std::to_string(n);
    if (only != 0 && n != only)
      continue;
    if (installed(n)) {
      log::i(kTag, "FFmpeg with libavcodec {}", n);
      return n;
    }
  }
  if (built.empty())
    return 0;
  const int other = unversioned();
  if (only == 0)
    for (const int n : kBuilt)
      if (n != 0 && n == other)
        return n;
  log::w(kTag,
         "no FFmpeg this a4l was built for (libavcodec {}{}); apps get no "
         "compressed sound from a4l",
         built,
         other != 0 ? "; installed: " + std::to_string(other) : std::string());
  return 0;
}

int ff_major() {
  static const int major = [] {
    const char* named = std::getenv("ACL_FFMPEG");
    return find_ffmpeg(named != nullptr ? std::atoi(named) : 0);
  }();
  return major;
}

}  // namespace acl::media
