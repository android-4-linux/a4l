// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code. No GPL-3.0 sources.
//
// The source stamps of the two JNI libraries Soong builds in an AOSP tree
// (tools/aosp/graphics_jni, tools/aosp/gles_jni). Each library carries the
// stamp of the sources it was compiled from; a4l is built with the stamps of
// the sources beside it (tools/stamp_jni.py) and compares.
//
// A library states its own stamp. A match says the library is not out of
// date; it says nothing of where the library came from.
#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace acl::runtime {

// What this a4l expects: generated at build time (jni_stamp_expected.cpp).
extern const char kExpectedGraphicsJniStamp[];
extern const char kExpectedGlesJniStamp[];

// 64 lower-case hex digits and nothing else. What a library hands back is
// checked with this before it is compared or printed.
bool jni_stamp_is_valid(std::string_view stamp) noexcept;

// The stamp this a4l expects of a library of that kind ("graphics", "gles");
// empty for a kind it does not know.
std::string_view jni_stamp_expected(std::string_view kind) noexcept;

struct JniStampInFile {
  std::string kind;   // "graphics" or "gles"
  std::string stamp;  // valid, as jni_stamp_is_valid
};

// The stamp marker in a library file, read from its bytes: the file is not
// loaded and nothing in it runs, so it may be for another architecture.
// Nothing for a file that cannot be read or has no well-formed marker.
std::optional<JniStampInFile> jni_stamp_read_file(const std::string& path);

enum class JniStampVerdict { Match, Mismatch, Unstamped };

// Compare what a loaded library returned from its stamp function (null: it
// has none) with what this a4l expects of that kind.
JniStampVerdict jni_stamp_judge(std::string_view kind,
                                const char* from_library) noexcept;

}  // namespace acl::runtime
