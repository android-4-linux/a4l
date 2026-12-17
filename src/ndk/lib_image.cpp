// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l. No GPL-3.0 sources.

#include "ndk/lib_image.h"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <string>
#include <utility>

namespace acl::ndk {
namespace {

constexpr std::string_view kSeparator = "!/";
// The smallest page Android's linker maps a library by.
constexpr std::uint64_t kPage = 4096;

}  // namespace

bool is_archive_path(std::string_view path) noexcept {
  return path.find(kSeparator) != std::string_view::npos;
}

std::optional<LibImage> LibImage::open(std::string_view path) {
  LibImage image;
  if (const auto bang = path.find(kSeparator); bang != std::string_view::npos) {
    pkg::ZipError err;
    image.apk_ = pkg::Apk::open(std::string(path.substr(0, bang)), err);
    if (!image.apk_)
      return std::nullopt;
    const pkg::Apk::Entry* e =
        image.apk_->find(path.substr(bang + kSeparator.size()));
    if (e == nullptr)
      return std::nullopt;
    const auto bytes = image.apk_->stored(*e, err);
    if (!bytes || bytes->empty() ||
        static_cast<std::uint64_t>(bytes->data() - image.apk_->bytes().data()) %
                kPage !=
            0)
      return std::nullopt;
    image.data_ = bytes->data();
    image.size_ = bytes->size();
    return image;
  }

  const int fd = ::open(std::string(path).c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0)
    return std::nullopt;
  struct stat st{};
  if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0) {
    ::close(fd);
    return std::nullopt;
  }
  const auto size = static_cast<std::size_t>(st.st_size);
  void* m = ::mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
  ::close(fd);
  if (m == MAP_FAILED)
    return std::nullopt;
  image.map_ = m;
  image.data_ = static_cast<const std::uint8_t*>(m);
  image.size_ = size;
  return image;
}

LibImage::LibImage(LibImage&& o) noexcept
    : apk_(std::move(o.apk_)),
      map_(std::exchange(o.map_, nullptr)),
      data_(std::exchange(o.data_, nullptr)),
      size_(std::exchange(o.size_, 0)) {}

LibImage::~LibImage() {
  if (map_ != nullptr)
    ::munmap(map_, size_);
}

}  // namespace acl::ndk
