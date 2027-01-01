# SPDX-License-Identifier: Apache-2.0
# Provenance: plan.md §2, §4 Phase 3. No GPL-3.0 sources.
#
# media/ — MediaCodec shim -> V4L2 stateless M2M primary, FFmpeg sw fallback
# (LGPL, dynamic link only). MediaPlayer facade. The zero-copy video-decode path
# ([[flutter-texture-bridge]] M5): VideoDecoder produces DRM_PRIME dma-buf frames the
# ImageReader consumer imports with no copy.
media_sources = files('media.cpp', 'audio_decoder.cpp', 'audio_codec.cpp', 'audio_file_writer.cpp',
                      'file_recorder.cpp', 'h264_color.cpp', 'read_hold.cpp', 'sound_player.cpp',
                      'sound_reader.cpp')
media_deps = [fmt_dep]   # via log/log.h
if have_ffmpeg
  # Headers only: FFmpeg is dlopen'd at run time (audio_decoder.cpp, video_decoder.cpp).
  media_deps += ff_dep
endif
# VideoDecoder needs the GL/dma-buf interchange (gfx::DmabufFrame) and FFmpeg headers (dlopen'd at
# runtime, RTLD_LOCAL — no link, like soundpool). Built only when both are present.
if have_gl and have_ffmpeg
  media_sources += files('video_decoder.cpp')
  media_deps += [gl_libdrm_dep]  # drm_fourcc.h (DRM_FORMAT_MOD_*)
endif
# GstCodec: the same decoder interface over GStreamer's installed decoders, for a device whose
# hardware decoder FFmpeg does not reach.
if have_gl and have_gst
  media_sources += files('gst_codec.cpp')
  media_deps += gst_full + [gl_libdrm_dep]
endif
# DmaCodec: the same interface over dmabuf-codec's engines, which drive a hardware decoder
# with no media framework in between.
if have_dmabuf_codec
  media_sources += files('dma_codec.cpp')
  media_deps += [dmabuf_codec_dep]
endif
media_lib = static_library(
  'acl_media',
  media_sources,
  include_directories : [config_inc, core_inc],
  dependencies : media_deps,
)
module_libs += media_lib

# Dev tool + zero-copy proof for the video-decode path: hardware-decode a clip (VAAPI), map each
# frame to a DRM_PRIME dma-buf, ahb_import it (no copy), and sample it via GL_TEXTURE_EXTERNAL_OES.
# Headless (surfaceless EGL on a render node). Built only when GL + FFmpeg are present.
if have_gl and have_ffmpeg
  video_decode_probe = executable(
    'acl-video-decode-probe',
    files('video_decode_probe_main.cpp'),
    include_directories : [config_inc, core_inc],
    link_with : [media_lib, gfx_lib, acl_log],
    dependencies : [fmt_dep, egl_dep, glesv2_dep, gbm_dep, gl_libdrm_dep] + ff_dep,
    install : false,
    build_rpath : a4l_lib_rpath,
  )
endif

# Dev tool: a hardware-decoded clip on a real compositor's video plane, single process or
# across the --split boundary, with no app and no VM. Run by hand against a live compositor.
if have_wcs and have_vulkan and have_dmabuf_codec
  video_plane_probe = executable(
    'acl-video-plane-probe',
    files('video_plane_probe_main.cpp'),
    include_directories : [config_inc, core_inc],
    link_with : [media_lib, wm_lib, gfx_lib, acl_log, ipc_lib],
    dependencies : wm_deps + [fmt_dep, dmabuf_codec_dep],
    install : false,
    build_rpath : a4l_lib_rpath,
  )
endif

if have_ffmpeg
  # Decodes an elementary audio stream through media::AudioDecoder as a MediaCodec client
  # would, and reports what came out. Driven by tests/integration/run_audio_decode_test.py.
  audio_decode_probe = executable(
    'acl-audio-decode-probe',
    files('audio_decode_probe_main.cpp'),
    include_directories : [config_inc, core_inc],
    link_with : [media_lib, acl_log],
    dependencies : [fmt_dep],
    install : false,
    build_rpath : a4l_lib_rpath,
  )
endif
