// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design; pread(2). No GPL-3.0 sources.
#include "media/sound_reader.h"

#include "media/ff_dispatch.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <limits>

namespace acl::media {
namespace {

class FileSource : public ByteSource {
 public:
  FileSource(int fd, std::int64_t offset, std::int64_t length)
      : fd_(fd), offset_(offset), length_(length) {}
  ~FileSource() override { ::close(fd_); }
  FileSource(const FileSource&) = delete;
  FileSource& operator=(const FileSource&) = delete;

  int read_at(std::int64_t at, std::uint8_t* out, int n) override {
    if (at < 0)
      return -1;
    n = static_cast<int>(std::min<std::int64_t>(n, length_ - at));
    if (n <= 0)
      return 0;
    for (;;) {
      const ssize_t r = ::pread(fd_, out, std::size_t(n), offset_ + at);
      if (r >= 0)
        return static_cast<int>(r);
      if (errno != EINTR)
        return -1;
    }
  }
  std::int64_t size() override { return length_; }

 private:
  const int fd_;
  const std::int64_t offset_;
  const std::int64_t length_;
};

}  // namespace

std::unique_ptr<ByteSource> file_source(int fd,
                                        std::int64_t offset,
                                        std::int64_t length) {
  struct stat st{};
  if (offset < 0 || length < 0 || ::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode))
    return nullptr;
  const int own = ::fcntl(fd, F_DUPFD_CLOEXEC, 3);
  if (own < 0)
    return nullptr;
  const std::int64_t there = std::max<std::int64_t>(st.st_size - offset, 0);
  return std::make_unique<FileSource>(own, offset, std::min(length, there));
}

std::unique_ptr<SoundReader> SoundReader::open(
    [[maybe_unused]] std::unique_ptr<ByteSource> from,
    std::string* error,
    [[maybe_unused]] Output want) {
  std::string scratch;
  if (error == nullptr)
    error = &scratch;
  ACL_FF_RETURN(make_sound_reader(std::move(from), want, error));
  *error = kNoFfmpeg;
  return nullptr;
}

}  // namespace acl::media
