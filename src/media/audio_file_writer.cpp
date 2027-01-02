// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design. No GPL-3.0 sources.
#include "media/audio_file_writer.h"

#include "media/ff_dispatch.h"

#include <array>

namespace acl::media {
namespace {

constexpr std::array kAacRates = {8000,  11025, 12000, 16000, 22050, 24000,
                                  32000, 44100, 48000, 64000, 88200, 96000};
constexpr std::array kOpusRates = {8000, 12000, 16000, 24000, 48000};

template <std::size_t N>
int at_least(const std::array<int, N>& rates, int wanted) noexcept {
  for (const int r : rates)
    if (r >= wanted)
      return r;
  return rates.back();
}

}  // namespace

int AudioFileWriter::rate_for(AudioFileConfig::Codec codec,
                              int wanted) noexcept {
  return codec == AudioFileConfig::Codec::kOpus ? at_least(kOpusRates, wanted)
                                                : at_least(kAacRates, wanted);
}

std::unique_ptr<AudioFileWriter> AudioFileWriter::create(
    [[maybe_unused]] const AudioFileConfig& config,
    [[maybe_unused]] int fd,
    std::string* error) {
  std::string scratch;
  if (error == nullptr)
    error = &scratch;
  ACL_FF_RETURN(make_audio_file_writer(config, fd, error));
  *error = kNoFfmpeg;
  return nullptr;
}

}  // namespace acl::media
