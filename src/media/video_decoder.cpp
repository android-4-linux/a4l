// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design. No GPL-3.0 sources.
#include "media/video_decoder.h"

#if ACL_HAVE_GL

#include "media/ff_dispatch.h"

namespace acl::media {

std::unique_ptr<VideoDecoder> VideoDecoder::open(const std::string& path,
                                                 std::string* error) {
  ACL_FF_RETURN(open_video(path, error));
  if (error != nullptr)
    *error = kNoFfmpeg;
  return nullptr;
}

bool probe_media(const std::string& path, MediaInfo* out, std::string* error) {
  ACL_FF_RETURN(probe(path, out, error));
  if (error != nullptr)
    *error = kNoFfmpeg;
  return false;
}

std::unique_ptr<Demuxer> Demuxer::open(const std::string& path,
                                       std::string* error) {
  ACL_FF_RETURN(open_demuxer(path, error));
  if (error != nullptr)
    *error = kNoFfmpeg;
  return nullptr;
}

std::unique_ptr<CodecDecoder> CodecDecoder::configure(const std::string& mime,
                                                      const std::uint8_t* csd,
                                                      std::size_t csd_size,
                                                      int width,
                                                      int height,
                                                      std::string* error) {
  // The device's own engines need no FFmpeg, and every build of this part
  // has them: with no FFmpeg that fits, any build does.
  ACL_FF_RETURN_ANY(
      make_codec_decoder(mime, csd, csd_size, width, height, error));
}

}  // namespace acl::media

#endif  // ACL_HAVE_GL
