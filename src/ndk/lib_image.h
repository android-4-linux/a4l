// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l. The "archive!/entry" library path is documented in
// the Android NDK docs (dlopen, "Opening shared libraries directly from an
// APK"). No GPL-3.0 sources.

#ifndef ACL_NDK_LIB_IMAGE_H
#define ACL_NDK_LIB_IMAGE_H

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

#include "pkg/apk.h"

namespace acl::ndk {

// A native library's bytes, mapped read-only: a file, or an entry of an APK
// ("/path/base.apk!/lib/x86_64/libfoo.so"), which Android's linker maps where
// it lies. Such an entry has to be stored, not compressed, and to start on a
// page; any other is not opened here, as the linker would refuse it.
class LibImage {
 public:
  static std::optional<LibImage> open(std::string_view path);

  ~LibImage();
  LibImage(LibImage&& o) noexcept;
  LibImage(const LibImage&) = delete;
  LibImage& operator=(const LibImage&) = delete;
  LibImage& operator=(LibImage&&) = delete;

  const std::uint8_t* data() const noexcept { return data_; }
  std::size_t size() const noexcept { return size_; }

 private:
  LibImage() = default;

  std::optional<pkg::Apk> apk_;  // holds the mapping of an entry
  void* map_ = nullptr;          // a file's own mapping
  const std::uint8_t* data_ = nullptr;
  std::size_t size_ = 0;
};

// Whether `path` names a library inside an archive.
bool is_archive_path(std::string_view path) noexcept;

}  // namespace acl::ndk

#endif  // ACL_NDK_LIB_IMAGE_H
