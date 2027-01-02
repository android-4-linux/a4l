# SPDX-License-Identifier: Apache-2.0
# Provenance: plan.md §2, §4 Phase 3. No GPL-3.0 sources.
#
# media/ — MediaCodec shim -> V4L2 stateless M2M primary, FFmpeg sw fallback
# (LGPL, dynamic link only). MediaPlayer facade. The zero-copy video-decode path
# ([[flutter-texture-bridge]] M5): VideoDecoder produces DRM_PRIME dma-buf frames the
# ImageReader consumer imports with no copy.
media_sources = files('media.cpp', 'audio_decoder.cpp', 'audio_codec.cpp', 'audio_file_writer.cpp',
                      'ff_dispatch.cpp', 'file_recorder.cpp', 'h264_color.cpp', 'read_hold.cpp',
                      'sound_player.cpp', 'sound_reader.cpp')
media_deps = [fmt_dep]   # via log/log.h
# The fronts of VideoDecoder, Demuxer and CodecDecoder, whose work is in ff_video_decoder.cpp.
if have_gl and have_ffmpeg
  media_sources += files('video_decoder.cpp')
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
# The parts over FFmpeg, once for each major version in ff_builds, each against its own headers and
# in a namespace of its own. Headers only: FFmpeg is dlopen'd at run time, RTLD_LOCAL, and
# ff_dispatch.cpp picks the build that fits what is installed.
ff_objects = []
ff_sound_objects = []
foreach major, deps : ff_builds
  ff_args = ['-DACL_FF_NS=ff' + major]
  ff_sound = static_library(
    'acl_ffsound' + major,
    files('ff_sound_reader.cpp'),
    cpp_args : ff_args,
    include_directories : [config_inc, core_inc],
    dependencies : deps + [fmt_dep],
    pic : true,
  )
  ff_sources = files('ff_audio_decoder.cpp', 'ff_audio_file_writer.cpp')
  if have_gl
    ff_sources += files('ff_video_decoder.cpp')
  endif
  ff_lib = static_library(
    'acl_ff' + major,
    ff_sources,
    cpp_args : ff_args,
    include_directories : [config_inc, core_inc],
    dependencies : deps + media_deps + (have_gl ? [gl_libdrm_dep] : []),
  )
  ff_sound_objects += ff_sound.extract_all_objects(recursive : false)
  ff_objects += ff_lib.extract_all_objects(recursive : false)
endforeach
media_lib = static_library(
  'acl_media',
  media_sources,
  objects : ff_objects + ff_sound_objects,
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
    dependencies : [fmt_dep, egl_dep, glesv2_dep, gbm_dep, gl_libdrm_dep],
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

# libsoundpool.so — a4l's replacement for the host-absent libsoundpool.so. android.media.SoundPool
# .<clinit> does System.loadLibrary("soundpool"); ART loads THIS and calls JNI_OnLoad, which binds
# a4l's SoundPool natives (FFmpeg decode + polyphonic mix through the audio Sink). It is here and
# not in audio/ for SoundReader. FFmpeg is dlopen()'d at run time (RTLD_LOCAL), so its transitive
# OpenSSL never enters the global scope, where it would clash with AOSP conscrypt's BoringSSL.
if have_ffmpeg
  # SoundReader alone: the rest of media/ brings in the GPU libraries.
  sound_reader_lib = static_library(
    'acl_sound_reader',
    files('ff_dispatch.cpp', 'sound_reader.cpp'),
    objects : ff_sound_objects,
    include_directories : [config_inc, core_inc],
    dependencies : [fmt_dep],
    pic : true,
  )
  # dlopen is in libdl before glibc 2.34.
  # threads: glibc before 2.34 has pthread_* in libpthread, and the link has no-undefined.
  sp_deps = [fmt_dep, jni_dep, cxx.find_library('dl', required : false), dependency('threads')]
  if have_pipewire
    sp_deps += pw_dep
  endif
  shared_library(
    'soundpool',
    files('../audio/soundpool.cpp'),
    include_directories : [config_inc, core_inc],
    link_with : [audio_lib, sound_reader_lib, acl_log],
    dependencies : sp_deps,
    name_prefix : 'lib',
    # Not a library anything links: ART loads it by name. Beside a4l's other private
    # files and out of the linker's path; a4l opens it from there itself, before ART
    # asks for it by name (ACL_PKGLIBDIR, runtime/jvm_vm.cpp).
    install : true,
    install_dir : get_option('libdir') / 'a4l',
  )
endif
