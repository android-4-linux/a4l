// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design; the FFmpeg public API (libav*, LGPL,
// dynamic link only). No GPL-3.0 sources.
//
// The sound of a file, decoded as it is read: 16-bit PCM at the file's own
// rate. For android.media.MediaPlayer.
#ifndef ACL_MEDIA_SOUND_READER_H
#define ACL_MEDIA_SOUND_READER_H

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace acl::media {

// Where a file's bytes come from. Used by one thread at a time.
class ByteSource {
 public:
  virtual ~ByteSource() = default;
  // Up to `n` bytes from `at`: how many, 0 at the end, or -1.
  virtual int read_at(std::int64_t at, std::uint8_t* out, int n) = 0;
  virtual std::int64_t size() = 0;  // -1 where it is not known
};

// `length` bytes of `fd` from `offset`, or as many as there are. The file is
// duplicated, and its position is not used. nullptr if `fd` is not a file.
std::unique_ptr<ByteSource> file_source(int fd,
                                        std::int64_t offset,
                                        std::int64_t length);

class SoundReader {
 public:
  // nullptr and *error where there is no sound in it, or none this host's
  // FFmpeg reads.
  // What read() gives; 0 is the sound's own, with more than two channels
  // mixed to two.
  struct Output {
    int sample_rate = 0;
    int channels = 0;
  };
  static std::unique_ptr<SoundReader> open(std::unique_ptr<ByteSource> from,
                                           std::string* error) {
    return open(std::move(from), error, Output());
  }
  static std::unique_ptr<SoundReader> open(std::unique_ptr<ByteSource> from,
                                           std::string* error,
                                           Output want);
  virtual ~SoundReader() = default;
  SoundReader(const SoundReader&) = delete;
  SoundReader& operator=(const SoundReader&) = delete;

  virtual int sample_rate() const noexcept = 0;
  virtual int channels() const noexcept = 0;  // 1 or 2; more are mixed to 2
  virtual std::int64_t duration_ms()
      const noexcept = 0;  // -1 where it is not known

  // The next of the sound, interleaved, in place of what `pcm` held. Empty at
  // the end, and after a part that could not be read.
  virtual void read(std::vector<std::int16_t>* pcm) = 0;
  // read() goes on from there, to the sample where the file says its times.
  virtual bool seek(std::int64_t ms) = 0;

 protected:
  SoundReader() = default;
};

}  // namespace acl::media

#endif  // ACL_MEDIA_SOUND_READER_H
