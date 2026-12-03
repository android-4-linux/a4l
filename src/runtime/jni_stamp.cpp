// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code. No GPL-3.0 sources.
#include "runtime/jni_stamp.h"

#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

namespace acl::runtime {
namespace {

constexpr std::string_view kMarker = "A4L_JNI_STAMP:";
constexpr std::size_t kStampLen = 64;
constexpr std::size_t kKindMax = 16;
// The longest marker: prefix, kind, ':' and the stamp.
constexpr std::size_t kMarkerMax = kMarker.size() + kKindMax + 1 + kStampLen;

// A marker starting at `at` in `buf`, if one is whole and well formed there.
std::optional<JniStampInFile> parse_marker(std::string_view buf,
                                           std::size_t at) {
  std::string_view rest = buf.substr(at + kMarker.size());
  const std::size_t colon = rest.find(':');
  if (colon == std::string_view::npos || colon == 0 || colon > kKindMax)
    return std::nullopt;
  const std::string_view kind = rest.substr(0, colon);
  for (const char c : kind) {
    if (c < 'a' || c > 'z')
      return std::nullopt;
  }
  rest.remove_prefix(colon + 1);
  if (rest.size() < kStampLen)
    return std::nullopt;
  const std::string_view stamp = rest.substr(0, kStampLen);
  if (!jni_stamp_is_valid(stamp))
    return std::nullopt;
  return JniStampInFile{std::string(kind), std::string(stamp)};
}

}  // namespace

bool jni_stamp_is_valid(std::string_view stamp) noexcept {
  if (stamp.size() != kStampLen)
    return false;
  for (const char c : stamp) {
    const bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    if (!hex)
      return false;
  }
  return true;
}

std::string_view jni_stamp_expected(std::string_view kind) noexcept {
  if (kind == "graphics")
    return kExpectedGraphicsJniStamp;
  if (kind == "gles")
    return kExpectedGlesJniStamp;
  return {};
}

std::optional<JniStampInFile> jni_stamp_read_file(const std::string& path) {
  const std::unique_ptr<std::FILE, int (*)(std::FILE*)> f(
      std::fopen(path.c_str(), "rbe"), &std::fclose);
  if (!f)
    return std::nullopt;
  // One pass in blocks, keeping the tail of each so that a marker across a
  // block boundary is still found. Memory is bounded whatever the file is.
  constexpr std::size_t kBlock = 1U << 16;
  std::vector<char> buf(kMarkerMax + kBlock);
  std::size_t have = 0;
  for (;;) {
    const std::size_t got =
        std::fread(buf.data() + have, 1, buf.size() - have, f.get());
    have += got;
    const std::string_view view(buf.data(), have);
    std::size_t from = 0;
    for (;;) {
      const std::size_t at = view.find(kMarker, from);
      if (at == std::string_view::npos)
        break;
      if (auto found = parse_marker(view, at))
        return found;
      from = at + 1;
    }
    if (got == 0)
      return std::nullopt;
    // Keep what could be the start of a marker cut by the block's end.
    const std::size_t keep = have < kMarkerMax ? have : kMarkerMax;
    std::memmove(buf.data(), buf.data() + (have - keep), keep);
    have = keep;
  }
}

JniStampVerdict jni_stamp_judge(std::string_view kind,
                                const char* from_library) noexcept {
  if (from_library == nullptr)
    return JniStampVerdict::Unstamped;
  // Bounded: the pointer is the library's, and is not trusted to end.
  const std::string_view got(from_library,
                             ::strnlen(from_library, kStampLen + 1));
  if (!jni_stamp_is_valid(got))
    return JniStampVerdict::Unstamped;
  return got == jni_stamp_expected(kind) ? JniStampVerdict::Match
                                         : JniStampVerdict::Mismatch;
}

}  // namespace acl::runtime
