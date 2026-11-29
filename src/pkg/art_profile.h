// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code. The two formats are read from Apache-2.0
// sources as references: profile 010 from androidx profileinstaller
// (ProfileTranscoder.java), profile 015 from AOSP
// art/libprofile/profile/profile_compilation_info.cc. No GPL-3.0 sources.
#ifndef ACL_PKG_ART_PROFILE_H
#define ACL_PKG_ART_PROFILE_H

// An APK built with a baseline profile carries it as
// assets/dexopt/baseline.prof: the classes and methods its developers found
// the app loads at startup or runs hot. dex2oat compiles just those with
// --compiler-filter=speed-profile, but it cannot read the file as shipped. The
// APK holds profile version 010, which Android's profile installer rewrites
// for the ART on the device, and the ART a4l runs reads only 015. This is that
// rewrite.
//
// 015 also records each dex file's type and method id counts, which 010 does
// not carry; the installer takes them from baseline.profm. Here they come from
// the dex headers in the APK, which also shows whether the profile was made
// for these dex files.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "pkg/apk.h"

namespace acl::pkg {

// A dex file in the APK, as ART identifies it.
struct ProfileDexFile {
  std::uint32_t checksum = 0;  // the zip entry's CRC-32, ART's checksum for it
  std::uint32_t type_ids = 0;  // from the dex header
  std::uint32_t method_ids = 0;  // from the dex header
};

// Fills `out` for the dex file named `name` in the APK (classes.dex,
// classes2.dex, ...); false if there is none.
using ProfileDexLookup =
    std::function<bool(std::string_view name, ProfileDexFile& out)>;

struct ArtProfile {
  std::vector<std::uint8_t> bytes;  // the 015 profile
  std::size_t dex_files = 0;        // dex files it covers
  std::size_t skipped = 0;          // entries for dex files the APK lacks
  std::size_t classes = 0;
  std::size_t methods = 0;
};

// ART refuses an app profile larger than this once inflated.
inline constexpr std::size_t kArtAppProfileLimit = 1500000;

// Rewrite `baseline`, a 010 profile, as a 015 profile. `location` is the path
// the runtime loads the APK from; ART keys each dex file by its file name. An
// entry for a dex file the APK lacks, or one whose checksum or method count
// differs, is left out: it is from another build of the app, and ART would
// not use it. Returns nullopt and fills `error` if `baseline` is malformed,
// nothing in it matches, or the result is more than ART reads.
std::optional<ArtProfile> convert_baseline_profile(
    std::span<const std::uint8_t> baseline,
    const ProfileDexLookup& dex,
    std::string_view location,
    std::string& error);

// The same for the profile in `apk`. Returns nullopt with `error` empty when
// the APK carries no profile.
std::optional<ArtProfile> art_profile_from_apk(const Apk& apk,
                                               std::string_view location,
                                               std::string& error);

}  // namespace acl::pkg

#endif  // ACL_PKG_ART_PROFILE_H
