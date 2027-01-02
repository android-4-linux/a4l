// SPDX-License-Identifier: Apache-2.0
// Provenance: FFmpeg public API (libav*, LGPL, dynamic link only — dlopen'd
// RTLD_LOCAL, per plan.md policy and mirroring src/audio/soundpool.cpp's FFmpeg
// isolation), the VAAPI hwaccel setup (avcodec_get_hw_config +
// AV_HWDEVICE_TYPE_VAAPI + a get_format callback) and DRM_PRIME export
// (av_hwframe_map AV_HWFRAME_MAP_DIRECT -> AVDRMFrameDescriptor,
// hwcontext_drm.h). No GPL-3.0 sources.

#include "media/ff_parts.h"

#include <dlfcn.h>
#include <drm_fourcc.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#if __has_include(<libavcodec/bsf.h>)
#include <libavcodec/bsf.h>  // its own header since FFmpeg 4.3
#endif
#include <libavformat/avformat.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_drm.h>
#include <libavutil/pixdesc.h>
}

#include "gfx/sw_frame_pool.h"
#include "log/log.h"
#include "media/codec_engine.h"
#include "media/dma_codec.h"
#include "media/ff_open.h"
#include "media/gst_codec.h"
#include "media/h264_color.h"
#include "media/read_hold.h"

namespace acl::media::ACL_FF_NS {
namespace {
constexpr const char* kTag = "acl.media.video";

// ── FFmpeg resolved at runtime (RTLD_LOCAL), like soundpool — keeps its
// transitive deps private.
struct Ff {
#define FF_FN(n) decltype(&::n) n = nullptr
  FF_FN(av_malloc);
  FF_FN(av_strerror);
  FF_FN(av_frame_alloc);
  FF_FN(av_frame_free);
  FF_FN(av_frame_clone);
  FF_FN(av_frame_unref);
  FF_FN(av_frame_apply_cropping);
  FF_FN(av_packet_alloc);
  FF_FN(av_packet_free);
  FF_FN(av_packet_unref);
  FF_FN(av_buffer_ref);
  FF_FN(av_buffer_unref);
  FF_FN(avformat_open_input);
  FF_FN(avformat_find_stream_info);
  FF_FN(avformat_close_input);
  FF_FN(av_find_best_stream);
  FF_FN(av_read_frame);
  FF_FN(avcodec_find_decoder);
  FF_FN(avcodec_find_decoder_by_name);
  FF_FN(avcodec_alloc_context3);
  FF_FN(avcodec_parameters_to_context);
  FF_FN(avcodec_parameters_copy);
  FF_FN(av_bsf_get_by_name);
  FF_FN(av_bsf_alloc);
  FF_FN(av_bsf_init);
  FF_FN(av_bsf_send_packet);
  FF_FN(av_bsf_receive_packet);
  FF_FN(av_bsf_free);
  FF_FN(avcodec_open2);
  FF_FN(avcodec_free_context);
  FF_FN(avcodec_get_hw_config);
  FF_FN(avcodec_send_packet);
  FF_FN(avcodec_receive_frame);
  FF_FN(avcodec_flush_buffers);
  FF_FN(av_hwdevice_ctx_create);
  FF_FN(av_hwframe_map);
  FF_FN(av_hwdevice_find_type_by_name);
  FF_FN(av_hwdevice_get_type_name);
#undef FF_FN
  bool ok = false;
};
Ff g_ff;
bool g_ff_tried = false;

bool load_ffmpeg() {
  if (g_ff_tried)
    return g_ff.ok;
  g_ff_tried = true;
  void* h[3] = {
      ff_open(kTag, "libavutil.so", LIBAVUTIL_VERSION_MAJOR, "avutil_version"),
      ff_open(kTag, "libavcodec.so", LIBAVCODEC_VERSION_MAJOR,
              "avcodec_version"),
      ff_open(kTag, "libavformat.so", LIBAVFORMAT_VERSION_MAJOR,
              "avformat_version"),
  };
  for (void* x : h)
    if (x == nullptr) {
      log::w(kTag, "FFmpeg dlopen failed; video decode off");
      return false;
    }
  auto sym = [&](const char* n) -> void* {
    for (void* x : h)
      if (void* s = ::dlsym(x, n))
        return s;
    return nullptr;
  };
  bool all = true;
#define FF_BIND(n)                                        \
  do {                                                    \
    g_ff.n = reinterpret_cast<decltype(g_ff.n)>(sym(#n)); \
    if (!g_ff.n) {                                        \
      all = false;                                        \
      log::w(kTag, "FFmpeg missing {}", #n);              \
    }                                                     \
  } while (0)
  FF_BIND(av_malloc);
  FF_BIND(av_strerror);
  FF_BIND(av_frame_alloc);
  FF_BIND(av_frame_free);
  FF_BIND(av_frame_clone);
  FF_BIND(av_frame_unref);
  FF_BIND(av_frame_apply_cropping);
  FF_BIND(av_packet_alloc);
  FF_BIND(av_packet_free);
  FF_BIND(av_packet_unref);
  FF_BIND(av_buffer_ref);
  FF_BIND(av_buffer_unref);
  FF_BIND(avformat_open_input);
  FF_BIND(avformat_find_stream_info);
  FF_BIND(avformat_close_input);
  FF_BIND(av_find_best_stream);
  FF_BIND(av_read_frame);
  FF_BIND(avcodec_find_decoder);
  FF_BIND(avcodec_find_decoder_by_name);
  FF_BIND(avcodec_alloc_context3);
  FF_BIND(avcodec_parameters_to_context);
  FF_BIND(avcodec_parameters_copy);
  FF_BIND(av_bsf_get_by_name);
  FF_BIND(av_bsf_alloc);
  FF_BIND(av_bsf_init);
  FF_BIND(av_bsf_send_packet);
  FF_BIND(av_bsf_receive_packet);
  FF_BIND(av_bsf_free);
  FF_BIND(avcodec_open2);
  FF_BIND(avcodec_free_context);
  FF_BIND(avcodec_get_hw_config);
  FF_BIND(avcodec_send_packet);
  FF_BIND(avcodec_receive_frame);
  FF_BIND(avcodec_flush_buffers);
  FF_BIND(av_hwdevice_ctx_create);
  FF_BIND(av_hwframe_map);
  FF_BIND(av_hwdevice_find_type_by_name);
  FF_BIND(av_hwdevice_get_type_name);
#undef FF_BIND
  g_ff.ok = all;
  log::i(kTag, "FFmpeg video decode {}",
         all ? "ready (RTLD_LOCAL)" : "unavailable");
  return all;
}

// The decoder's negotiated hardware pixel format, stashed in ctx->opaque so
// get_format can return it.
enum AVPixelFormat get_hw_format(AVCodecContext* ctx,
                                 const enum AVPixelFormat* fmts) {
  const auto want = static_cast<enum AVPixelFormat>(
      reinterpret_cast<std::intptr_t>(ctx->opaque));
  for (const enum AVPixelFormat* p = fmts; *p != AV_PIX_FMT_NONE; ++p)
    if (*p == want)
      return *p;
  log::w(kTag, "get_format: hw pixfmt not offered; falling back to software");
  return fmts[0];
}

// Shared backend selection (file + packet decoders): attach a HW decode device
// to `ctx`. Preference VAAPI (x86) then DRM (V4L2-request stateless, ARM) via
// avcodec_get_hw_config; ACL_HWDEC_DEVICE overrides the device type. On a
// match, sets ctx->hw_device_ctx + get_format and returns the device in
// *hw_dev. A named vendor M2M decoder (rkmpp/v4l2m2m) may match none — it
// self-produces DRM_PRIME, so leaving no hwdevice is valid. So is a decoder
// with no device at all: its frames are in system memory and are copied
// (sw_to_dmabuf). Always returns true.
bool configure_hw_decode(AVCodecContext* ctx,
                         const AVCodec* codec,
                         AVBufferRef** hw_dev,
                         bool* hw = nullptr) {
  if (hw != nullptr)
    *hw = false;
  enum AVPixelFormat hw_pixfmt = AV_PIX_FMT_NONE;
  enum AVHWDeviceType hw_type = AV_HWDEVICE_TYPE_NONE;
  enum AVHWDeviceType prefs[2] = {AV_HWDEVICE_TYPE_VAAPI, AV_HWDEVICE_TYPE_DRM};
  int nprefs = 2;
  if (const char* dev = std::getenv("ACL_HWDEC_DEVICE")) {
    prefs[0] = g_ff.av_hwdevice_find_type_by_name(dev);
    nprefs = 1;
  }
  for (int pi = 0; pi < nprefs && hw_type == AV_HWDEVICE_TYPE_NONE; ++pi) {
    if (prefs[pi] == AV_HWDEVICE_TYPE_NONE)
      continue;
    for (int i = 0;; ++i) {
      const AVCodecHWConfig* cfg = g_ff.avcodec_get_hw_config(codec, i);
      if (cfg == nullptr)
        break;
      if ((cfg->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) &&
          cfg->device_type == prefs[pi]) {
        hw_pixfmt = cfg->pix_fmt;
        hw_type = prefs[pi];
        break;
      }
    }
  }
  if (hw_type != AV_HWDEVICE_TYPE_NONE) {
    const char* node = std::getenv("ACL_DRM_RENDER_NODE");
    if (g_ff.av_hwdevice_ctx_create(hw_dev, hw_type,
                                    (node && *node) ? node : nullptr, nullptr,
                                    0) < 0) {
      // No such device here (no VAAPI driver, no render node). The decoder
      // still decodes, into system memory; sw_to_dmabuf copies each frame.
      *hw_dev = nullptr;
      log::w(kTag, "no {} device; decoding {} in software",
             g_ff.av_hwdevice_get_type_name(hw_type), codec->name);
      return true;
    }
    ctx->hw_device_ctx = g_ff.av_buffer_ref(*hw_dev);
    ctx->opaque =
        reinterpret_cast<void*>(static_cast<std::intptr_t>(hw_pixfmt));
    ctx->get_format = get_hw_format;
    if (hw != nullptr)
      *hw = true;
    log::i(kTag, "hw decode via {} ({})",
           g_ff.av_hwdevice_get_type_name(hw_type), codec->name);
  } else {
    log::i(kTag, "decode via {} (no hwdevice)", codec->name);
  }
  return true;
}

// Shared DRM_PRIME descriptor -> gfx::DmabufFrame (file + packet decoders).
// Flattens EVERY layer's planes (VAAPI/radeonsi exports NV12 as R8 luma + GR88
// chroma layers, not one NV12 layer — reading only layer0 drops chroma) and
// sets the combined YUV fourcc from the plane count. Single-object only.
int drm_desc_to_dmabuf(const AVDRMFrameDescriptor* desc,
                       std::uint32_t w,
                       std::uint32_t h,
                       gfx::DmabufFrame* out) {
  if (desc == nullptr || desc->nb_objects < 1 || desc->nb_layers < 1)
    return -1;
  if (desc->nb_objects != 1)
    return -2;  // multi-object (per-plane fds) not yet supported
  gfx::DmabufFrame f{};
  f.fd = desc->objects[0].fd;
  f.width = w;
  f.height = h;
  f.modifier = desc->objects[0].format_modifier;
  f.modifier_tiled = f.modifier != 0 && f.modifier != DRM_FORMAT_MOD_INVALID;
  std::uint32_t pc = 0;
  std::uint64_t total = 0;
  for (int L = 0; L < desc->nb_layers && pc < gfx::DmabufFrame::kMaxPlanes;
       ++L) {
    const AVDRMLayerDescriptor& layer = desc->layers[L];
    for (int P = 0; P < layer.nb_planes && pc < gfx::DmabufFrame::kMaxPlanes;
         ++P) {
      f.planes[pc].offset = static_cast<std::uint32_t>(layer.planes[P].offset);
      f.planes[pc].stride = static_cast<std::uint32_t>(layer.planes[P].pitch);
      const std::uint64_t end =
          f.planes[pc].offset +
          static_cast<std::uint64_t>(f.planes[pc].stride) * h;
      if (end > total)
        total = end;
      ++pc;
    }
  }
  f.plane_count = pc;
  f.mem_size = total;
  f.host_mapped = false;
  // Two planes are NV12, or P010 where the samples are 16 bits wide: one
  // layer of that format, or (radeonsi) a layer of R16 luma and one of
  // GR1616 chroma. Calling a 10-bit frame NV12 gave it half its row length,
  // and nothing imported it.
  if (pc == 2)
    f.drm_format = desc->layers[0].format == DRM_FORMAT_P010 ||
                           desc->layers[0].format == DRM_FORMAT_R16
                       ? DRM_FORMAT_P010
                       : DRM_FORMAT_NV12;
  else if (pc == 3)
    f.drm_format = DRM_FORMAT_YUV420;
  else
    f.drm_format = desc->layers[0].format;
  *out = f;
  return 1;
}

// A hardware frame's size: its own, which FFmpeg gives with the right and
// bottom crops already taken off (crop_hw_frame applies the rest), not the
// size the decoder was configured with: a stream can be larger than that, or
// change size partway. The configured size only where the frame gives none.
std::uint32_t frame_width(const AVFrame* f, std::uint32_t configured) {
  return f != nullptr && f->width > 0 ? static_cast<std::uint32_t>(f->width)
                                      : configured;
}
std::uint32_t frame_height(const AVFrame* f, std::uint32_t configured) {
  return f != nullptr && f->height > 0 ? static_cast<std::uint32_t>(f->height)
                                       : configured;
}

// A DRM_PRIME descriptor for a decoded frame: a hwaccel surface (VAAPI/DRM)
// mapped DIRECT (zero-copy export, no download), or a vendor M2M decoder's
// already-DRM_PRIME frame used as-is. nullptr on fail.
const AVDRMFrameDescriptor* map_drm(AVFrame* hw, AVFrame* drm) {
  if (hw->format == AV_PIX_FMT_DRM_PRIME)
    return reinterpret_cast<const AVDRMFrameDescriptor*>(hw->data[0]);
  drm->format = AV_PIX_FMT_DRM_PRIME;
  if (g_ff.av_hwframe_map(drm, hw,
                          AV_HWFRAME_MAP_DIRECT | AV_HWFRAME_MAP_READ) < 0)
    return nullptr;
  return reinterpret_cast<const AVDRMFrameDescriptor*>(drm->data[0]);
}

// True for a frame the decoder left in system memory: a software decoder, or
// a hardware one that hands back mapped buffers (FFmpeg's V4L2 M2M wrapper).
bool is_sw_frame(const AVFrame* f) {
  return f->format != AV_PIX_FMT_DRM_PRIME && f->hw_frames_ctx == nullptr;
}

// How a software frame's samples are laid out, for the copy.
enum class Chroma { k420, k422, k444 };
struct SwLayout {
  bool ok = false;
  bool deep = false;   // 16 bits a sample: copied into P010
  bool nv = false;     // Cb,Cr interleaved in plane 1 (NV12, P010)
  unsigned shift = 0;  // how far a sample is below the top of its 16 bits
  Chroma chroma = Chroma::k420;
};

// The layouts a software decoder gives: planar 4:2:0, 4:2:2 and 4:4:4, 8 to
// 16 bits (more than 8 kept in the low bits of each 16), and NV12 and P010.
SwLayout sw_layout(int format) {
  const auto planar = [](unsigned bits, Chroma c) {
    return SwLayout{true, bits > 8, false, bits > 8 ? 16 - bits : 0, c};
  };
  switch (format) {
    case AV_PIX_FMT_NV12:
      return {true, false, true, 0, Chroma::k420};
    case AV_PIX_FMT_P010LE:
      return {true, true, true, 0, Chroma::k420};
    case AV_PIX_FMT_YUV420P:
    case AV_PIX_FMT_YUVJ420P:
      return planar(8, Chroma::k420);
    case AV_PIX_FMT_YUV420P9LE:
      return planar(9, Chroma::k420);
    case AV_PIX_FMT_YUV420P10LE:
      return planar(10, Chroma::k420);
    case AV_PIX_FMT_YUV420P12LE:
      return planar(12, Chroma::k420);
    case AV_PIX_FMT_YUV420P14LE:
      return planar(14, Chroma::k420);
    case AV_PIX_FMT_YUV420P16LE:
      return planar(16, Chroma::k420);
    case AV_PIX_FMT_YUV422P:
    case AV_PIX_FMT_YUVJ422P:
      return planar(8, Chroma::k422);
    case AV_PIX_FMT_YUV422P9LE:
      return planar(9, Chroma::k422);
    case AV_PIX_FMT_YUV422P10LE:
      return planar(10, Chroma::k422);
    case AV_PIX_FMT_YUV422P12LE:
      return planar(12, Chroma::k422);
    case AV_PIX_FMT_YUV422P14LE:
      return planar(14, Chroma::k422);
    case AV_PIX_FMT_YUV422P16LE:
      return planar(16, Chroma::k422);
    case AV_PIX_FMT_YUV444P:
    case AV_PIX_FMT_YUVJ444P:
      return planar(8, Chroma::k444);
    case AV_PIX_FMT_YUV444P9LE:
      return planar(9, Chroma::k444);
    case AV_PIX_FMT_YUV444P10LE:
      return planar(10, Chroma::k444);
    case AV_PIX_FMT_YUV444P12LE:
      return planar(12, Chroma::k444);
    case AV_PIX_FMT_YUV444P14LE:
      return planar(14, Chroma::k444);
    case AV_PIX_FMT_YUV444P16LE:
      return planar(16, Chroma::k444);
    default:
      return {};
  }
}

// Copies a system-memory frame into a dma-buf from *pool (made on first use,
// and again when the picture's size or depth changes), so it goes down the
// same path as a hardware surface at the cost of one copy: 8 bits into NV12,
// more into P010, with the sample at the top of its 16 bits. 4:2:2 and 4:4:4
// are made 4:2:0 on the way.
bool sw_to_dmabuf(const AVFrame* f,
                  std::shared_ptr<gfx::SwFramePool>* pool,
                  gfx::DmabufFrame* out,
                  std::string* error) {
  const SwLayout l = sw_layout(f->format);
  if (!l.ok) {
    if (error)
      *error =
          "software frame is not YUV 4:2:0, 4:2:2 or 4:4:4 (pixel format " +
          std::to_string(f->format) + ")";
    return false;
  }
  if (f->width <= 0 || f->height <= 0 || f->data[0] == nullptr ||
      f->data[1] == nullptr || (!l.nv && f->data[2] == nullptr) ||
      f->linesize[0] < f->width) {
    if (error)
      *error = "malformed software frame";
    return false;
  }
  const auto w = static_cast<std::uint32_t>(f->width);
  const auto h = static_cast<std::uint32_t>(f->height);
  if (*pool == nullptr || (*pool)->width() != w || (*pool)->height() != h ||
      (*pool)->deep() != l.deep) {
    *pool = gfx::SwFramePool::create(w, h, error, l.deep);
    if (*pool == nullptr)
      return false;
    log::i(kTag, "software frames {}x{}: copied to {} dma-bufs{}", w, h,
           l.deep ? "P010" : "NV12",
           l.chroma == Chroma::k420 ? "" : ", chroma made 4:2:0");
  }
  const std::uint8_t* const planes[3] = {f->data[0], f->data[1],
                                         l.nv ? nullptr : f->data[2]};
  const int strides[3] = {f->linesize[0], f->linesize[1],
                          l.nv ? 0 : f->linesize[2]};
  if (l.chroma != Chroma::k420)
    return (*pool)->write_down_420(planes, strides, l.chroma == Chroma::k444,
                                   l.shift, out, error);
  return l.deep
             ? (*pool)->write_420_16(planes, strides, l.nv, l.shift, out, error)
             : (*pool)->write_420(planes, strides, l.nv, out, error);
}

// What the stream said of its matrix and range, onto the frame made of `f`.
// FFmpeg's numbers for a matrix are H.273's.
void note_color(const AVFrame* f, gfx::DmabufFrame* out) {
  out->yuv_matrix = static_cast<std::uint8_t>(f->colorspace);
  out->yuv_full_range = f->color_range == AVCOL_RANGE_JPEG;
}

// The decoders are opened with apply_cropping off: FFmpeg's own cropping
// drops a hardware frame's left and top crop. A software frame is cropped
// here by moving its data pointers. Unaligned: aligned, FFmpeg rounds the
// left crop down to keep the pointers aligned, and a picture cropped 16
// from the left came out 16 wider, from x 0. The pointers go only to
// sw_to_dmabuf()'s copy, never back to FFmpeg. False where the crop does
// not fit the frame.
bool crop_sw_frame(AVFrame* f) {
  return g_ff.av_frame_apply_cropping(f, AV_FRAME_CROP_UNALIGNED) >= 0;
}

// The picture in a hardware frame's surface, from its crop: its size and
// where it starts. Left alone where the frame says no crop (a decoder that
// fills none in keeps the context's size, as before) or one that does not
// fit it.
void crop_hw_frame(const AVFrame* f, gfx::DmabufFrame* out) {
  if (f->width <= 0 || f->height <= 0 ||
      (f->crop_left == 0 && f->crop_right == 0 && f->crop_top == 0 &&
       f->crop_bottom == 0))
    return;
  const auto w = static_cast<std::size_t>(f->width);
  const auto h = static_cast<std::size_t>(f->height);
  if (f->crop_left >= w || f->crop_right >= w - f->crop_left ||
      f->crop_top >= h || f->crop_bottom >= h - f->crop_top)
    return;
  out->crop_x = static_cast<std::uint32_t>(f->crop_left);
  out->crop_y = static_cast<std::uint32_t>(f->crop_top);
  out->width = static_cast<std::uint32_t>(w - f->crop_left - f->crop_right);
  out->height = static_cast<std::uint32_t>(h - f->crop_top - f->crop_bottom);
  // The memory the planes span, to the buffer's last row.
  std::uint64_t total = 0;
  for (std::uint32_t i = 0; i < out->plane_count; ++i)
    total = std::max(
        total, out->planes[i].offset +
                   std::uint64_t{out->planes[i].stride} * out->buffer_height());
  out->mem_size = total;
}

// MediaCodec MIME -> AVCodecID (the video codecs a4l targets). AV_CODEC_ID_NONE
// if unmapped.
enum AVCodecID codec_id_for_mime(const std::string& mime) {
  if (mime == "video/avc")
    return AV_CODEC_ID_H264;
  if (mime == "video/hevc")
    return AV_CODEC_ID_HEVC;
  if (mime == "video/x-vnd.on2.vp8")
    return AV_CODEC_ID_VP8;
  if (mime == "video/x-vnd.on2.vp9")
    return AV_CODEC_ID_VP9;
  if (mime == "video/av01")
    return AV_CODEC_ID_AV1;
  if (mime == "video/mp4v-es")
    return AV_CODEC_ID_MPEG4;
  if (mime == "video/3gpp")
    return AV_CODEC_ID_H263;
  if (mime == "video/mpeg2")
    return AV_CODEC_ID_MPEG2VIDEO;
  return AV_CODEC_ID_NONE;
}
}  // namespace

class FfVideoDecoder final : public VideoDecoder {
 public:
  FfVideoDecoder();
  ~FfVideoDecoder() override;
  int next_frame(gfx::DmabufFrame* out, std::string* error) override;
  std::uint32_t width() const override;
  std::uint32_t height() const override;

  struct Impl;
  std::unique_ptr<Impl> d_;
};

struct FfVideoDecoder::Impl {
  AVFormatContext* fmt = nullptr;
  AVCodecContext* codec = nullptr;
  AVBufferRef* hw_device = nullptr;
  AVPacket* pkt = nullptr;
  AVFrame* hw_frame = nullptr;   // the decoded VAAPI surface
  AVFrame* drm_frame = nullptr;  // hw_frame mapped to DRM_PRIME (its descriptor
                                 // owns the dma-buf fds)
  int stream_index = -1;
  std::uint32_t width = 0, height = 0;
  std::shared_ptr<gfx::SwFramePool> sw_pool;  // software frames only

  ~Impl() {
    if (drm_frame)
      g_ff.av_frame_free(&drm_frame);
    if (hw_frame)
      g_ff.av_frame_free(&hw_frame);
    if (pkt)
      g_ff.av_packet_free(&pkt);
    if (codec)
      g_ff.avcodec_free_context(&codec);
    if (hw_device)
      g_ff.av_buffer_unref(&hw_device);
    if (fmt)
      g_ff.avformat_close_input(&fmt);
  }
};

FfVideoDecoder::FfVideoDecoder() : d_(std::make_unique<Impl>()) {}
FfVideoDecoder::~FfVideoDecoder() = default;

std::uint32_t FfVideoDecoder::width() const {
  return d_->width;
}
std::uint32_t FfVideoDecoder::height() const {
  return d_->height;
}

std::unique_ptr<VideoDecoder> open_video(const std::string& path,
                                         std::string* error) {
  auto fail = [&](const char* m) -> std::unique_ptr<VideoDecoder> {
    if (error)
      *error = m;
    return nullptr;
  };
  if (!load_ffmpeg())
    return fail("FFmpeg unavailable");

  auto dec = std::make_unique<FfVideoDecoder>();
  FfVideoDecoder::Impl* d = dec->d_.get();

  if (g_ff.avformat_open_input(&d->fmt, path.c_str(), nullptr, nullptr) < 0)
    return fail("open_input failed");
  if (g_ff.avformat_find_stream_info(d->fmt, nullptr) < 0)
    return fail("find_stream_info failed");

#if LIBAVFORMAT_VERSION_MAJOR >= 59
  const AVCodec* codec = nullptr;
  d->stream_index =
      g_ff.av_find_best_stream(d->fmt, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
#else  // FFmpeg 4: the decoder comes back through a non-const pointer
  AVCodec* found = nullptr;
  d->stream_index =
      g_ff.av_find_best_stream(d->fmt, AVMEDIA_TYPE_VIDEO, -1, -1, &found, 0);
  const AVCodec* codec = found;
#endif
  if (d->stream_index < 0 || codec == nullptr)
    return fail("no video stream");

  // Backend selection — the zero-copy DRM_PRIME output + import is IDENTICAL
  // across all; only the device/driver differs. ACL_VIDEO_DECODER forces a
  // named decoder (e.g. h264_v4l2m2m / h264_rkmpp on ARM/automotive boards —
  // the V4L2 M2M vendor decoders, which use the M2M hardware and output
  // DRM_PRIME directly, needing no hwdevice). Otherwise the default decoder + a
  // HW device: VAAPI on x86 desktop, or DRM (V4L2-request stateless — RK3588
  // rkvdec etc.) on ARM.
  if (const char* named = std::getenv("ACL_VIDEO_DECODER")) {
    if (const AVCodec* nc = g_ff.avcodec_find_decoder_by_name(named))
      codec = nc;
    else
      log::w(kTag, "ACL_VIDEO_DECODER='{}' not found; using default {}", named,
             codec->name);
  }

  d->codec = g_ff.avcodec_alloc_context3(codec);
  if (d->codec == nullptr)
    return fail("alloc codec context failed");
  if (g_ff.avcodec_parameters_to_context(
          d->codec, d->fmt->streams[d->stream_index]->codecpar) < 0)
    return fail("parameters_to_context failed");
  if (!configure_hw_decode(d->codec, codec, &d->hw_device))
    return fail("av_hwdevice_ctx_create failed");
  d->codec->apply_cropping = 0;  // see crop_sw_frame()
  if (g_ff.avcodec_open2(d->codec, codec, nullptr) < 0)
    return fail("avcodec_open2 failed");
  d->width = static_cast<std::uint32_t>(d->codec->width);
  d->height = static_cast<std::uint32_t>(d->codec->height);

  d->pkt = g_ff.av_packet_alloc();
  d->hw_frame = g_ff.av_frame_alloc();
  d->drm_frame = g_ff.av_frame_alloc();
  if (!d->pkt || !d->hw_frame || !d->drm_frame)
    return fail("frame/packet alloc failed");

  log::i(kTag, "opened {}x{} VAAPI decode (stream {})", d->width, d->height,
         d->stream_index);
  return dec;
}

int FfVideoDecoder::next_frame(gfx::DmabufFrame* out, std::string* error) {
  auto err = [&](const char* m) -> int {
    if (error)
      *error = m;
    return -1;
  };
  if (out == nullptr)
    return err("null out");
  Impl* d = d_.get();

  // Release the previous frame's DRM mapping (its dma-buf fds) before decoding
  // the next.
  g_ff.av_frame_unref(d->drm_frame);
  g_ff.av_frame_unref(d->hw_frame);

  for (;;) {
    int r = g_ff.avcodec_receive_frame(d->codec, d->hw_frame);
    if (r == 0)
      break;  // got a decoded surface
    if (r == AVERROR_EOF)
      return 0;  // end of stream
    if (r != AVERROR(EAGAIN))
      return err("avcodec_receive_frame failed");
    // Need more input: read + send the next video packet (or drain at EOF).
    int rr = g_ff.av_read_frame(d->fmt, d->pkt);
    if (rr == AVERROR_EOF) {
      g_ff.avcodec_send_packet(d->codec, nullptr);
      continue;
    }  // flush
    if (rr < 0)
      return err("av_read_frame failed");
    if (d->pkt->stream_index == d->stream_index) {
      const int sr = g_ff.avcodec_send_packet(d->codec, d->pkt);
      g_ff.av_packet_unref(d->pkt);
      if (sr < 0 && sr != AVERROR(EAGAIN))
        return err("avcodec_send_packet failed");
    } else {
      g_ff.av_packet_unref(d->pkt);
    }
  }

  if (is_sw_frame(d->hw_frame)) {
    if (!crop_sw_frame(d->hw_frame))
      return err("a software frame's crop does not fit it");
    if (!sw_to_dmabuf(d->hw_frame, &d->sw_pool, out, error))
      return -1;
    note_color(d->hw_frame, out);
    return 1;
  }
  const AVDRMFrameDescriptor* desc = map_drm(d->hw_frame, d->drm_frame);
  if (desc == nullptr)
    return err(
        "av_hwframe_map(DRM_PRIME) failed (decoder not outputting a hw "
        "surface?)");
  const int rc = drm_desc_to_dmabuf(desc, frame_width(d->hw_frame, d->width),
                                    frame_height(d->hw_frame, d->height), out);
  if (rc == -2)
    return err("multi-object DRM frame (per-plane fds) not yet supported");
  if (rc != 1)
    return err("empty/invalid DRM descriptor");
  crop_hw_frame(d->hw_frame, out);
  note_color(d->hw_frame, out);
  return 1;
}

// ── Demuxer (MediaExtractor's role)
// ───────────────────────────────────────────────────────────────
namespace {
const char* mime_for_codec_id(enum AVCodecID id) {
  switch (id) {
    case AV_CODEC_ID_H264:
      return "video/avc";
    case AV_CODEC_ID_HEVC:
      return "video/hevc";
    case AV_CODEC_ID_VP8:
      return "video/x-vnd.on2.vp8";
    case AV_CODEC_ID_VP9:
      return "video/x-vnd.on2.vp9";
    case AV_CODEC_ID_AV1:
      return "video/av01";
    case AV_CODEC_ID_MPEG4:
      return "video/mp4v-es";
    case AV_CODEC_ID_MPEG2VIDEO:
      return "video/mpeg2";
    default:
      return "";
  }
}
}  // namespace

namespace {

// The container's MIME as Android names it, from FFmpeg's demuxer name (a
// comma-separated list of the formats one demuxer reads).
std::string container_mime(const char* format, bool has_video) {
  const std::string f = format != nullptr ? format : "";
  auto is = [&](const char* name) { return f.find(name) != std::string::npos; };
  if (is("mp4") || is("mov") || is("3gp"))
    return has_video ? "video/mp4" : "audio/mp4";
  if (is("webm") || is("matroska"))
    return has_video ? "video/webm" : "audio/webm";
  if (is("ogg"))
    return has_video ? "video/ogg" : "audio/ogg";
  if (is("mp3"))
    return "audio/mpeg";
  if (is("wav"))
    return "audio/x-wav";
  if (is("flac"))
    return "audio/flac";
  if (is("aac"))
    return "audio/aac";
  if (is("amr"))
    return "audio/amr";
  if (is("mpegts"))
    return "video/mp2ts";
  return "";
}

// The rotation a video track's display matrix asks for, as Android gives it:
// degrees clockwise, a multiple of 90. The matrix is 3x3 in 16.16 fixed point,
// rows first; a phone held upright while recording writes (0, 1, -1, 0), which
// is 90.
int rotation_of(const AVStream* st) {
  // With the codec parameters since libavcodec 60.30 (FFmpeg 6.1); with the
  // stream before.
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(60, 30, 100)
  const AVPacketSideData* all = st->codecpar->coded_side_data;
  const int count = st->codecpar->nb_coded_side_data;
#else
  const AVPacketSideData* all = st->side_data;
  const int count = st->nb_side_data;
#endif
  for (int i = 0; i < count; ++i) {
    const AVPacketSideData& sd = all[i];
    if (sd.type != AV_PKT_DATA_DISPLAYMATRIX ||
        sd.size < 9 * sizeof(std::int32_t) || sd.data == nullptr)
      continue;
    std::int32_t m[2];
    std::memcpy(m, sd.data, sizeof(m));
    const int quarter = m[0] == 0 ? (m[1] > 0 ? 1 : 3) : (m[0] > 0 ? 0 : 2);
    return quarter * 90;
  }
  return 0;
}

}  // namespace

bool probe(const std::string& path, MediaInfo* out, std::string* error) {
  auto fail = [&](const char* m) {
    if (error)
      *error = m;
    return false;
  };
  if (out == nullptr)
    return fail("no result");
  if (!load_ffmpeg())
    return fail("FFmpeg unavailable");
  AVFormatContext* fmt = nullptr;
  if (g_ff.avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0)
    return fail("open_input failed");
  if (g_ff.avformat_find_stream_info(fmt, nullptr) < 0) {
    g_ff.avformat_close_input(&fmt);
    return fail("find_stream_info failed");
  }
  MediaInfo info;
  info.tracks = static_cast<int>(fmt->nb_streams);
  if (fmt->duration != AV_NOPTS_VALUE && fmt->duration > 0)
    info.duration_us = fmt->duration;  // AV_TIME_BASE is microseconds
  info.bitrate = fmt->bit_rate > 0 ? fmt->bit_rate : 0;
  const int v =
      g_ff.av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
  if (v >= 0) {
    const AVStream* st = fmt->streams[v];
    info.has_video = true;
    info.width = st->codecpar->width;
    info.height = st->codecpar->height;
    info.rotation = rotation_of(st);
    info.video_frames = st->nb_frames > 0 ? st->nb_frames : 0;
    if (st->avg_frame_rate.num > 0 && st->avg_frame_rate.den > 0)
      info.frame_rate =
          static_cast<double>(st->avg_frame_rate.num) / st->avg_frame_rate.den;
    info.video_mime = mime_for_codec_id(st->codecpar->codec_id);
  }
  const int a =
      g_ff.av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
  if (a >= 0) {
    info.has_audio = true;
    info.sample_rate = fmt->streams[a]->codecpar->sample_rate;
  }
  info.mime = container_mime(fmt->iformat != nullptr ? fmt->iformat->name : "",
                             info.has_video);
  g_ff.avformat_close_input(&fmt);
  *out = info;
  return true;
}

class FfDemuxer final : public Demuxer {
 public:
  FfDemuxer();
  ~FfDemuxer() override;
  const std::string& mime() const override;
  const std::uint8_t* extradata() const override;
  std::size_t extradata_size() const override;
  int width() const override;
  int height() const override;
  int read_sample(const std::uint8_t** data,
                  std::size_t* size,
                  std::int64_t* pts_us,
                  std::string* error) override;

  struct DImpl;
  std::unique_ptr<DImpl> d_;
};

struct FfDemuxer::DImpl {
  AVFormatContext* fmt = nullptr;
  AVPacket* pkt = nullptr;
  // H.264 and HEVC out of a container that keeps them length-prefixed (MP4,
  // Matroska) are rewritten to Annex B, parameter sets included: what
  // MediaExtractor hands an app and what a MediaCodec engine is given.
  // nullptr for any other codec.
  AVBSFContext* bsf = nullptr;
  int stream_index = -1;
  std::string mime;
  std::vector<std::uint8_t> extradata;
  int width = 0, height = 0;
  ~DImpl() {
    if (bsf)
      g_ff.av_bsf_free(&bsf);
    if (pkt)
      g_ff.av_packet_free(&pkt);
    if (fmt)
      g_ff.avformat_close_input(&fmt);
  }
};

FfDemuxer::FfDemuxer() : d_(std::make_unique<DImpl>()) {}
FfDemuxer::~FfDemuxer() = default;

const std::string& FfDemuxer::mime() const {
  return d_->mime;
}
const std::uint8_t* FfDemuxer::extradata() const {
  return d_->extradata.empty() ? nullptr : d_->extradata.data();
}
std::size_t FfDemuxer::extradata_size() const {
  return d_->extradata.size();
}
int FfDemuxer::width() const {
  return d_->width;
}
int FfDemuxer::height() const {
  return d_->height;
}

std::unique_ptr<Demuxer> open_demuxer(const std::string& path,
                                      std::string* error) {
  auto fail = [&](const char* m) -> std::unique_ptr<Demuxer> {
    if (error)
      *error = m;
    return nullptr;
  };
  if (!load_ffmpeg())
    return fail("FFmpeg unavailable");
  auto dm = std::make_unique<FfDemuxer>();
  FfDemuxer::DImpl* d = dm->d_.get();
  if (g_ff.avformat_open_input(&d->fmt, path.c_str(), nullptr, nullptr) < 0)
    return fail("open_input failed");
  if (g_ff.avformat_find_stream_info(d->fmt, nullptr) < 0)
    return fail("find_stream_info failed");
  d->stream_index =
      g_ff.av_find_best_stream(d->fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
  if (d->stream_index < 0)
    return fail("no video stream");
  const AVCodecParameters* par = d->fmt->streams[d->stream_index]->codecpar;
  d->width = par->width;
  d->height = par->height;
  d->mime = mime_for_codec_id(par->codec_id);
  const char* to_annexb = par->codec_id == AV_CODEC_ID_H264 ? "h264_mp4toannexb"
                          : par->codec_id == AV_CODEC_ID_HEVC
                              ? "hevc_mp4toannexb"
                              : nullptr;
  if (to_annexb != nullptr) {
    // The filter passes a stream that is Annex B already through as it is.
    const AVBitStreamFilter* f = g_ff.av_bsf_get_by_name(to_annexb);
    if (f == nullptr || g_ff.av_bsf_alloc(f, &d->bsf) < 0)
      return fail("no Annex B bitstream filter");
    d->bsf->time_base_in = d->fmt->streams[d->stream_index]->time_base;
    if (g_ff.avcodec_parameters_copy(d->bsf->par_in, par) < 0 ||
        g_ff.av_bsf_init(d->bsf) < 0)
      return fail("Annex B bitstream filter did not start");
    par = d->bsf->par_out;  // its extradata is the parameter sets, Annex B
  }
  if (par->extradata != nullptr && par->extradata_size > 0)
    d->extradata.assign(par->extradata, par->extradata + par->extradata_size);
  d->pkt = g_ff.av_packet_alloc();
  if (!d->pkt)
    return fail("packet alloc failed");
  log::i(kTag, "demux {}x{} {} (extradata {}B)", d->width, d->height,
         d->mime.empty() ? "?" : d->mime.c_str(), d->extradata.size());
  return dm;
}

int FfDemuxer::read_sample(const std::uint8_t** data,
                           std::size_t* size,
                           std::int64_t* pts_us,
                           std::string* error) {
  DImpl* d = d_.get();
  g_ff.av_packet_unref(
      d->pkt);  // release the previous sample before overwriting it
  for (;;) {
    int r = g_ff.av_read_frame(d->fmt, d->pkt);
    if (r == AVERROR_EOF)
      return 0;
    if (r < 0) {
      if (error)
        *error = "av_read_frame failed";
      return -1;
    }
    if (d->pkt->stream_index == d->stream_index) {
      if (d->bsf != nullptr) {
        // Takes the packet; gives it back rewritten, one for one.
        if (g_ff.av_bsf_send_packet(d->bsf, d->pkt) < 0) {
          g_ff.av_packet_unref(d->pkt);
          if (error)
            *error = "Annex B bitstream filter refused a packet";
          return -1;
        }
        r = g_ff.av_bsf_receive_packet(d->bsf, d->pkt);
        if (r == AVERROR(EAGAIN))
          continue;
        if (r < 0) {
          if (error)
            *error = "Annex B bitstream filter failed";
          return -1;
        }
      }
      if (data)
        *data = d->pkt->data;
      if (size)
        *size = static_cast<std::size_t>(d->pkt->size);
      if (pts_us)
        *pts_us = d->pkt->pts;  // stream time_base units (MediaExtractor
                                // converts; test ignores)
      return 1;
    }
    g_ff.av_packet_unref(d->pkt);  // not our stream — skip
  }
}

// ── CodecDecoder (MediaCodec's decode engine)
// ─────────────────────────────────────────────────────
class FfCodecDecoder final : public CodecDecoder {
 public:
  FfCodecDecoder();
  ~FfCodecDecoder() override;
  int send_packet(const std::uint8_t* data,
                  std::size_t size,
                  std::int64_t pts_us,
                  std::string* error) override;
  int receive_frame(gfx::DmabufFrame* out,
                    std::int64_t* pts_us,
                    std::string* error) override;
  bool ended() const override;
  void flush() override;

  // Picks the engine and starts it. `first`: the stream's first access
  // unit, read for its format where `csd` has no SPS (it is sent later as
  // any other unit).
  bool start(const std::string& mime,
             const std::uint8_t* csd,
             std::size_t csd_size,
             const std::uint8_t* first,
             std::size_t first_size,
             int width,
             int height,
             std::string* error);

  struct CImpl;
  std::unique_ptr<CImpl> d_;
};

struct FfCodecDecoder::CImpl {
  AVCodecContext* codec = nullptr;
  AVBufferRef* hw_device = nullptr;
  AVPacket* pkt = nullptr;
  AVFrame* hw_frame = nullptr;
  AVFrame* drm_frame = nullptr;
  std::uint32_t width = 0, height = 0;
  std::shared_ptr<gfx::SwFramePool> sw_pool;  // software frames only
  // Set: this engine decodes, and nothing above is used.
  std::unique_ptr<CodecEngine> engine;
  // Set until the first access unit, when the decoder is picked: the csd
  // held no SPS, or the last decoder cannot go on after the end of a stream.
  // What configure() was given, kept for then.
  bool pending = false;
  bool ended = false;  // no frame is left after the end; an engine has its own
  bool end_sent = false;  // to the engine
  std::string mime;
  std::vector<std::uint8_t> csd;
  ~CImpl() {
    if (drm_frame)
      g_ff.av_frame_free(&drm_frame);
    if (hw_frame)
      g_ff.av_frame_free(&hw_frame);
    if (pkt)
      g_ff.av_packet_free(&pkt);
    if (codec)
      g_ff.avcodec_free_context(
          &codec);  // frees ctx->extradata (av_malloc'd) too
    if (hw_device)
      g_ff.av_buffer_unref(&hw_device);
  }
};

FfCodecDecoder::FfCodecDecoder() : d_(std::make_unique<CImpl>()) {}
FfCodecDecoder::~FfCodecDecoder() = default;

namespace {

// Whether `csd` holds no SPS of an H.264 or HEVC stream: the stream's format
// is then in its first access unit, and the engine is picked there.
bool sps_in_stream(const std::string& mime,
                   const std::uint8_t* csd,
                   std::size_t csd_size) {
  if (mime == "video/avc") {
    H264Format f;
    return !h264_format(csd, csd_size, &f);
  }
  if (mime != "video/hevc")
    return false;
  for (std::size_t i = 0; csd != nullptr && i + 3 < csd_size; ++i) {
    if (csd[i] == 0 && csd[i + 1] == 0 && csd[i + 2] == 1 &&
        ((csd[i + 3] >> 1) & 0x3f) == 33)  // SPS_NUT
      return false;
  }
  return true;
}

}  // namespace

std::unique_ptr<CodecDecoder> make_codec_decoder(const std::string& mime,
                                                 const std::uint8_t* csd,
                                                 std::size_t csd_size,
                                                 int width,
                                                 int height,
                                                 std::string* error) {
  auto dec = std::make_unique<FfCodecDecoder>();
  FfCodecDecoder::CImpl* d = dec->d_.get();
  if (sps_in_stream(mime, csd, csd_size)) {
    // A stream may be 10-bit, or a profile some engine does not take, and
    // nothing says so until its SPS comes. An engine picked without it may
    // not refuse the stream until data flows, when there is no other.
    d->pending = true;
    d->mime = mime;
    d->csd.assign(csd, csd + (csd != nullptr ? csd_size : 0));
    d->width = static_cast<std::uint32_t>(width > 0 ? width : 0);
    d->height = static_cast<std::uint32_t>(height > 0 ? height : 0);
    log::i(kTag,
           "{}: no SPS in the csd; the decoder is picked at the first "
           "access unit",
           mime);
    return dec;
  }
  if (!dec->start(mime, csd, csd_size, nullptr, 0, width, height, error))
    return nullptr;
  return dec;
}

bool FfCodecDecoder::start(const std::string& mime,
                           const std::uint8_t* csd,
                           std::size_t csd_size,
                           const std::uint8_t* first,
                           std::size_t first_size,
                           int width,
                           int height,
                           std::string* error) {
  auto fail = [&](const char* m) {
    if (error)
      *error = m;
    return false;
  };
  // Which engine decodes. FFmpeg with a hardware device (VAAPI, or a named
  // decoder) is used where there is one: that path is zero-copy and the one
  // x86 has run on. Where FFmpeg would decode in software, the device's
  // hardware decoder is tried directly (dmabuf-codec: V4L2, OpenMAX), then
  // through GStreamer, whose installed decoder may be that same hardware at
  // the cost of a copy; FFmpeg in software is what is left.
  // ACL_VIDEO_BACKEND=dma|gst|ffmpeg picks one outright, and the FFmpeg knobs
  // (ACL_VIDEO_DECODER, ACL_HWDEC_DEVICE) mean FFmpeg.
  const char* be = std::getenv("ACL_VIDEO_BACKEND");
  const std::string backend = be != nullptr ? be : "";
  const bool ffmpeg_asked = backend == "ffmpeg" ||
                            std::getenv("ACL_VIDEO_DECODER") != nullptr ||
                            std::getenv("ACL_HWDEC_DEVICE") != nullptr;
  CImpl* d = d_.get();
  d->mime = mime;
  d->csd.assign(csd, csd + (csd != nullptr ? csd_size : 0));
  d->width = static_cast<std::uint32_t>(width > 0 ? width : 0);
  d->height = static_cast<std::uint32_t>(height > 0 ? height : 0);
  // What the stream's SPS says of its format, from the csd or, where that
  // has none, the first access unit.
  H264Format avc_format;
  const bool avc_known =
      mime == "video/avc" && (h264_format(csd, csd_size, &avc_format) ||
                              h264_format(first, first_size, &avc_format));
  auto try_dma = [&](std::string* why) {
#if ACL_HAVE_DMABUF_CODEC
    // None of dmabuf-codec's engines decodes H.264 deeper than 8 bits or
    // other than 4:2:0 (VA has no profile for it), and one asked to may not
    // say so until data flows.
    if (avc_known && (avc_format.deep() || avc_format.chroma_format_idc != 1)) {
      if (why)
        *why = "no dmabuf-codec engine for H.264 profile " +
               std::to_string(avc_format.profile_idc);
      return false;
    }
    // The engines that give only 8-bit pictures are passed over for a deeper
    // stream here, at configure; one may otherwise take it and fail at the
    // first access unit, or give wrong colors.
    std::uint32_t depth = DmaCodec::bit_depth(mime, csd, csd_size);
    if (depth == 0)
      depth = DmaCodec::bit_depth(mime, first, first_size);
    // HEVC past 10-bit 4:2:0 likewise: the V4L2 and OpenMAX engines do not
    // decode it, and say so only at the first access unit (rpi-hevc-dec:
    // "only 8/10-bit 4:2:0 configured"), by when no other engine is tried.
    // VA, the last engine, decodes 8- and 10-bit 4:2:2 and 4:4:4 where the
    // GPU has the profile; it is passed over with them, and the stream goes
    // to GStreamer or FFmpeg.
    if (mime == "video/hevc") {
      int chroma = DmaCodec::chroma_format(mime, csd, csd_size);
      if (chroma < 0)
        chroma = DmaCodec::chroma_format(mime, first, first_size);
      if (depth > 10 || (chroma >= 0 && chroma != 1)) {
        if (why)
          *why = "no dmabuf-codec engine for HEVC past 10-bit 4:2:0";
        return false;
      }
    }
    d->engine =
        DmaCodec::configure(mime, csd, csd_size, width, height, why, depth);
    return d->engine != nullptr;
#else
    if (why)
      *why = "built without dmabuf-codec";
    return false;
#endif
  };
  auto try_gst = [&](std::string* why) {
#if ACL_HAVE_GST
    d->engine =
        GstCodec::configure(mime, csd, csd_size, why, first, first_size);
    return d->engine != nullptr;
#else
    if (why)
      *why = "built without GStreamer";
    return false;
#endif
  };
  // Where FFmpeg has no hardware to offer and was not asked for by name. Says
  // why neither took the stream: what fails after them has its own reason.
  auto try_others = [&] {
    if (ffmpeg_asked)
      return false;
    std::string dma_why;
    std::string gst_why;
    if (try_dma(&dma_why) || try_gst(&gst_why))
      return true;
    log::i(kTag, "{}: dmabuf-codec: {}; GStreamer: {}", mime, dma_why, gst_why);
    return false;
  };
  if (backend == "dma" || backend == "gst") {
    std::string why;
    if (!(backend == "dma" ? try_dma(&why) : try_gst(&why))) {
      if (error)
        *error = why;
      return false;
    }
    return true;
  }
  if (!load_ffmpeg()) {
    if (try_others())
      return true;
    return fail("FFmpeg unavailable");
  }
  const enum AVCodecID id = codec_id_for_mime(mime);
  if (id == AV_CODEC_ID_NONE)
    return fail("unsupported MIME");
  const AVCodec* codec = g_ff.avcodec_find_decoder(id);
  if (const char* named = std::getenv("ACL_VIDEO_DECODER")) {
    if (const AVCodec* nc = g_ff.avcodec_find_decoder_by_name(named))
      codec = nc;
  }
  if (codec == nullptr) {
    if (try_others())
      return true;
    return fail("no decoder for MIME");
  }
  d->codec = g_ff.avcodec_alloc_context3(codec);
  if (d->codec == nullptr)
    return fail("alloc codec context failed");
  d->codec->width = width;
  d->codec->height = height;
  // Codec-specific data (SPS/PPS) as the context's extradata. av_malloc'd (+
  // padding) so avcodec_free_context frees it; the decoder reads it at open
  // time.
  if (csd != nullptr && csd_size > 0) {
    auto* ed = static_cast<std::uint8_t*>(
        g_ff.av_malloc(csd_size + AV_INPUT_BUFFER_PADDING_SIZE));
    if (ed == nullptr)
      return fail("extradata alloc failed");
    std::memcpy(ed, csd, csd_size);
    std::memset(ed + csd_size, 0, AV_INPUT_BUFFER_PADDING_SIZE);
    d->codec->extradata = ed;
    d->codec->extradata_size = static_cast<int>(csd_size);
  }
  bool ff_hw = false;
  if (!configure_hw_decode(d->codec, codec, &d->hw_device, &ff_hw))
    return fail("av_hwdevice_ctx_create failed");
  if (!ff_hw && try_others())
    return true;  // the unopened FFmpeg context is freed with the decoder
  // Enlarge the HW surface pool: decoded VAAPI surfaces are exported zero-copy
  // and held downstream (the compositor keeps each wl_buffer until
  // wl_buffer.release). With only the decoder's tight default pool, those held
  // surfaces starve decode and it drops frames (~1/3 -> a stuttery 16fps). The
  // extras cover the in-flight plane buffers + a margin. Tunable via
  // ACL_VIDEO_EXTRA_FRAMES.
  d->codec->extra_hw_frames = [] {
    if (const char* e = std::getenv("ACL_VIDEO_EXTRA_FRAMES")) {
      int v = std::atoi(e);
      if (v >= 0)
        return v;
    }
    // A frame's surface is held until the last user of the frame lets go
    // (DmabufFrame::hold): the codec's queued output buffers (8), the
    // images a consumer has acquired, the plane's in-flight buffers (4).
    return 24;
  }();
  d->codec->apply_cropping = 0;  // see crop_sw_frame()
  if (g_ff.avcodec_open2(d->codec, codec, nullptr) < 0)
    return fail("avcodec_open2 failed");
  d->width = static_cast<std::uint32_t>(width > 0 ? width : d->codec->width);
  d->height =
      static_cast<std::uint32_t>(height > 0 ? height : d->codec->height);
  d->pkt = g_ff.av_packet_alloc();
  d->hw_frame = g_ff.av_frame_alloc();
  d->drm_frame = g_ff.av_frame_alloc();
  if (!d->pkt || !d->hw_frame || !d->drm_frame)
    return fail("frame/packet alloc failed");
  log::i(kTag, "MediaCodec decoder configured {} {}x{} ({})", mime, d->width,
         d->height, codec->name);
  return true;
}

bool FfCodecDecoder::ended() const {
  return d_->engine != nullptr ? d_->engine->ended() : d_->ended;
}

void FfCodecDecoder::flush() {
  CImpl* d = d_.get();
  d->ended = false;
  if (d->engine != nullptr && d->end_sent && !d->engine->resumes_after_end()) {
    auto next = std::make_unique<CImpl>();
    next->pending = true;
    next->mime = std::move(d->mime);
    next->csd = std::move(d->csd);
    next->width = d->width;
    next->height = d->height;
    d_ = std::move(next);
    return;
  }
  d->end_sent = false;
  if (d->pending)
    return;
  if (d->engine != nullptr)
    return d->engine->flush();
  g_ff.av_frame_unref(d->drm_frame);
  g_ff.av_frame_unref(d->hw_frame);
  g_ff.avcodec_flush_buffers(d->codec);
}

int FfCodecDecoder::send_packet(const std::uint8_t* data,
                                std::size_t size,
                                std::int64_t pts_us,
                                std::string* error) {
  CImpl* d = d_.get();
  if (d->pending) {
    if (data == nullptr || size == 0) {
      d->ended = true;  // the end, with nothing sent: nothing to drain
      return 0;
    }
    d->pending = false;
    d->ended = false;
    const std::string mime = std::move(d->mime);
    const std::vector<std::uint8_t> csd = std::move(d->csd);
    if (!start(mime, csd.empty() ? nullptr : csd.data(), csd.size(), data, size,
               static_cast<int>(d->width), static_cast<int>(d->height), error))
      return -1;
  }
  if (d->engine != nullptr) {
    const int r = d->engine->send_packet(data, size, pts_us, error);
    if (r == 0 && (data == nullptr || size == 0))
      d->end_sent = true;
    return r;
  }
  if (data == nullptr || size == 0) {  // end-of-stream: drain
    const int r = g_ff.avcodec_send_packet(d->codec, nullptr);
    if (r < 0 && r != AVERROR_EOF) {
      if (error)
        *error = "send EOS failed";
      return -1;
    }
    return 0;
  }
  // Borrow the caller's compressed buffer (small — the bitstream, NOT pixels;
  // the decoder deep-copies it internally since d->pkt->buf is null). Cleared
  // after so d->pkt never frees the caller's memory.
  d->pkt->data = const_cast<std::uint8_t*>(data);
  d->pkt->size = static_cast<int>(size);
  d->pkt->pts = pts_us;
  const int r = g_ff.avcodec_send_packet(d->codec, d->pkt);
  d->pkt->data = nullptr;
  d->pkt->size = 0;
  if (r == AVERROR(EAGAIN))
    return 1;  // output full — caller must receive_frame, then retry this
               // packet
  if (r < 0) {
    if (error) {
      char b[256] = {0};
      g_ff.av_strerror(r, b, sizeof(b));
      *error =
          "avcodec_send_packet failed (" + std::to_string(r) + " " + b + ")";
    }
    return -1;
  }
  return 0;
}

int FfCodecDecoder::receive_frame(gfx::DmabufFrame* out,
                                  std::int64_t* pts_us,
                                  std::string* error) {
  auto err = [&](const char* m) -> int {
    if (error)
      *error = m;
    return -1;
  };
  if (out == nullptr)
    return err("null out");
  CImpl* d = d_.get();
  if (d->pending)
    return 0;
  if (d->engine != nullptr)
    return d->engine->receive_frame(out, pts_us, error);
  g_ff.av_frame_unref(d->drm_frame);
  g_ff.av_frame_unref(d->hw_frame);
  const int r = g_ff.avcodec_receive_frame(d->codec, d->hw_frame);
  if (r == AVERROR_EOF)
    d->ended = true;  // drained
  if (r == AVERROR(EAGAIN) || r == AVERROR_EOF)
    return 0;
  if (r < 0)
    return err("avcodec_receive_frame failed");
  if (is_sw_frame(d->hw_frame)) {
    // The copy owns its buffer (out->hold); the decoder's frame is not needed
    // past this call.
    if (!crop_sw_frame(d->hw_frame))
      return err("a software frame's crop does not fit it");
    if (!sw_to_dmabuf(d->hw_frame, &d->sw_pool, out, error))
      return -1;
    note_color(d->hw_frame, out);
    if (pts_us)
      *pts_us = d->hw_frame->pts;
    return 1;
  }
  const AVDRMFrameDescriptor* desc = map_drm(d->hw_frame, d->drm_frame);
  if (desc == nullptr)
    return err("map DRM_PRIME failed (decoder not outputting a hw surface?)");
  const int rc = drm_desc_to_dmabuf(desc, frame_width(d->hw_frame, d->width),
                                    frame_height(d->hw_frame, d->height), out);
  if (rc == -2)
    return err("multi-object DRM frame (per-plane fds) not yet supported");
  if (rc != 1)
    return err("invalid DRM descriptor");
  crop_hw_frame(d->hw_frame, out);
  note_color(d->hw_frame, out);
  if (pts_us)
    *pts_us = d->hw_frame->pts;
  // Keep the surface out of the decoder's pool for as long as the frame is
  // in use. Without this the next receive_frame() returns it to the pool,
  // the decoder draws a later picture into it, and a frame still waiting to
  // be shown shows that later picture.
  struct Hold {
    AVFrame* hw = nullptr;
    AVFrame* drm = nullptr;
    ~Hold() {
      if (drm != nullptr)
        g_ff.av_frame_free(&drm);
      if (hw != nullptr)
        g_ff.av_frame_free(&hw);
    }
  };
  auto hold = std::make_shared<Hold>();
  hold->hw = g_ff.av_frame_clone(d->hw_frame);
  hold->drm = g_ff.av_frame_clone(d->drm_frame);
  if (hold->hw == nullptr)
    return err("out of memory holding the decoded frame");
  out->hold = hold_until_read(*out, std::move(hold));
  return 1;
}

}  // namespace acl::media::ACL_FF_NS
