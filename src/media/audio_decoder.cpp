// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design; the MIME types are those of
// android.media.MediaFormat. No GPL-3.0 sources.
#include "media/audio_decoder.h"

#include "media/ff_dispatch.h"

namespace acl::media {

bool AudioDecoder::known(std::string_view mime) noexcept {
  return mime == "audio/mp4a-latm" || mime == "audio/mpeg" ||
         mime == "audio/opus" || mime == "audio/vorbis" || mime == "audio/flac";
}

bool AudioDecoder::available([[maybe_unused]] std::string_view mime) {
  ACL_FF_RETURN(audio_decoder_available(mime));
  return false;
}

std::unique_ptr<AudioDecoder> AudioDecoder::configure(
    [[maybe_unused]] const Config& config,
    std::string* error) {
  ACL_FF_RETURN(make_audio_decoder(config, error));
  if (error != nullptr)
    *error = kNoFfmpeg;
  return nullptr;
}

}  // namespace acl::media
