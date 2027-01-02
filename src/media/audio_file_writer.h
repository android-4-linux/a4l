// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design; the FFmpeg public API (libav*, LGPL,
// dynamic link only). No GPL-3.0 sources.
//
// 16-bit PCM in, a sound file out: AAC in MP4, 3GPP or ADTS, Opus in Ogg or
// WebM. For android.media.MediaRecorder.
#ifndef ACL_MEDIA_AUDIO_FILE_WRITER_H
#define ACL_MEDIA_AUDIO_FILE_WRITER_H

#include <cstdint>
#include <memory>
#include <string>

namespace acl::media {

struct AudioFileConfig {
  enum class File { kMp4, k3gp, kAdts, kOgg, kWebm };
  enum class Codec { kAac, kOpus };
  File file = File::kMp4;
  Codec codec = Codec::kAac;
  int sample_rate = 8000;  // one of the codec's: see rate_for()
  int channels = 1;
  int bit_rate = 0;  // 0: the encoder's own choice
};

class AudioFileWriter {
 public:
  // The rate nearest to `wanted`, and not below it where there is one, that
  // `codec` encodes.
  static int rate_for(AudioFileConfig::Codec codec, int wanted) noexcept;

  // Writes from the start of `fd`, which it duplicates; what the file held
  // before is gone. nullptr and *error where the build or the host has no such
  // encoder, or the file cannot be written.
  static std::unique_ptr<AudioFileWriter> create(const AudioFileConfig& config,
                                                 int fd,
                                                 std::string* error);
  // Closes the file; one that was not finished has no index and does not play.
  virtual ~AudioFileWriter() = default;
  AudioFileWriter(const AudioFileWriter&) = delete;
  AudioFileWriter& operator=(const AudioFileWriter&) = delete;

  // Interleaved. False once something could not be encoded or written.
  virtual bool write(const std::int16_t* pcm, int frames) = 0;
  // The rest of the sound and the file's index, and closes the file. False if
  // any of it, or an earlier write(), failed.
  virtual bool finish() = 0;
  // The file so far, or the sound that will be in it.
  virtual std::int64_t bytes() const noexcept = 0;

 protected:
  AudioFileWriter() = default;
};

}  // namespace acl::media

#endif  // ACL_MEDIA_AUDIO_FILE_WRITER_H
