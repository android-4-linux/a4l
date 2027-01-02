// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design. No GPL-3.0 sources.
//
// What the parts of media/ over FFmpeg offer. FFmpeg's structs change between
// major versions, so these parts (ff_*.cpp) are compiled once for each major
// a4l is built for, against that major's headers and in a namespace of its
// own: ACL_FF_NS, ff62 for libavcodec 62. ff_dispatch.h picks one at run time.
//
// No include guard: ff_dispatch.h reads the declarations once per namespace.

#include "acl_config.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "media/audio_decoder.h"
#include "media/audio_file_writer.h"
#include "media/sound_reader.h"
#include "media/video_decoder.h"

namespace acl::media::ACL_FF_NS {

bool audio_decoder_available(std::string_view mime);
std::unique_ptr<AudioDecoder> make_audio_decoder(
    const AudioDecoder::Config& config,
    std::string* error);

// `error` is not null.
std::unique_ptr<SoundReader> make_sound_reader(std::unique_ptr<ByteSource> from,
                                               SoundReader::Output want,
                                               std::string* error);
std::unique_ptr<AudioFileWriter> make_audio_file_writer(
    const AudioFileConfig& config,
    int fd,
    std::string* error);

#if ACL_HAVE_GL
std::unique_ptr<VideoDecoder> open_video(const std::string& path,
                                         std::string* error);
bool probe(const std::string& path, MediaInfo* out, std::string* error);
std::unique_ptr<Demuxer> open_demuxer(const std::string& path,
                                      std::string* error);
std::unique_ptr<CodecDecoder> make_codec_decoder(const std::string& mime,
                                                 const std::uint8_t* csd,
                                                 std::size_t csd_size,
                                                 int width,
                                                 int height,
                                                 std::string* error);
#endif

}  // namespace acl::media::ACL_FF_NS
