# SPDX-License-Identifier: Apache-2.0
# Provenance: plan.md §2, ADR-1, ADR-2, §4 Phase 1. No GPL-3.0 sources.
#
# runtime/ — the runtime spine: VM-embedding seam (ART target / JVM fallback /
# Null plumbing backend), class-loader plumbing, DEX/OAT cache, JNI registration
# tables. Consumes prebuilt AOSP `art` (host build) once R-1 lands.
runtime_sources = files('runtime.cpp', 'vm.cpp', 'split_vm.cpp', 'time_zone.cpp')

# The stamps this a4l expects of the two JNI libraries Soong builds from
# tools/aosp/graphics_jni and tools/aosp/gles_jni (tools/stamp_jni.py). In a source file
# of their own, so that a change to one of those files recompiles this and relinks, and
# nothing else. The list is what the stamp genrules in the two Android.bp name; the
# script fails the build if the two differ, so a file added there is tracked here.
jni_stamp_inputs = files(
  '../../tools/aosp/graphics_jni/Android.bp',
  '../../tools/aosp/graphics_jni/asset_fd.cpp',
  '../../tools/aosp/graphics_jni/camera_metadata.cpp',
  '../../tools/aosp/graphics_jni/camera_metadata.h',
  '../../tools/aosp/graphics_jni/camera_metadata_table.c',
  '../../tools/aosp/graphics_jni/gpu_dmabuf.cpp',
  '../../tools/aosp/graphics_jni/gpu_gl.cpp',
  '../../tools/aosp/graphics_jni/gpu_gl.h',
  '../../tools/aosp/graphics_jni/graphics_jni.cpp',
  '../../tools/aosp/graphics_jni/image_codec.cpp',
  '../../tools/aosp/graphics_jni/image_codec.h',
  '../../tools/aosp/graphics_jni/st_frame.h',
  '../../tools/aosp/graphics_jni/webview_functor.cpp',
  '../../tools/aosp/gles_jni/Android.bp',
  '../../tools/aosp/gles_jni/acl_gles_route.c',
  '../../tools/aosp/gles_jni/android_opengl_GLUtils.cpp',
  '../../tools/aosp/gles_jni/gles_shim.cpp',
  '../../tools/aosp/gles_jni/shim/android_runtime/AndroidRuntime.h',
  '../../tools/aosp/gles_jni/shim/utils/misc.h',
)
jni_stamp_expected_cpp = custom_target(
  'jni-stamp-expected',
  input : jni_stamp_inputs,
  output : 'jni_stamp_expected.cpp',
  command : [find_program('python3'), files('../../tools/stamp_jni.py'), 'gen', '@OUTPUT@',
             meson.project_source_root() / 'tools' / 'aosp' / 'graphics_jni',
             meson.project_source_root() / 'tools' / 'aosp' / 'gles_jni',
             '--inputs', '@INPUT@'],
  depend_files : files('../../tools/stamp_jni.py'),
)
runtime_sources += files('gpu_options.cpp', 'jni_stamp.cpp', 'runtime_dir.cpp', 'system_root.cpp')
runtime_sources += jni_stamp_expected_cpp
runtime_deps = [fmt_dep]   # via log/log.h; split_vm.cpp uses acl_ipc (header-only here, linked below)

# The two JNI-Invocation-API backends (OpenJDK fallback + host-ART target), compiled
# only when the JNI headers were found. The ART backend dlopen()s libart.so at
# runtime, so it needs libdl.
if have_jni
  runtime_sources += files('jvm_vm.cpp', 'framework_natives.cpp', 'audio_track_jni.cpp',
                           'binder_link_jni.cpp', 'local_socket_jni.cpp',
                           'ndk_audio.cpp', 'process_proc_jni.cpp',
                           'tone_generator_jni.cpp', 'host_altstack.cpp', 'debug_heap_jni.cpp',
                           'audio_effect_jni.cpp',
                           'audio_record_jni.cpp',
                           'media_player_jni.cpp',
                           'media_recorder_jni.cpp',
                           'camcorder_profile_jni.cpp')
  # android.renderscript: a4l's own natives for ScriptIntrinsicBlur.
  runtime_sources += files('renderscript_jni.cpp', 'rs_blur.cpp')
  # android.app.NativeActivity and android.view.InputQueue over the bionic loader.
  runtime_sources += files('native_activity_jni.cpp')
  if have_gl
    # android.media.ImageReader native underside over gfx::BufferQueue (Flutter external textures).
    runtime_sources += files('image_reader_jni.cpp')
    # A Surface another process draws into.
    runtime_sources += files('remote_surface.cpp')
    # A SurfaceView an app draws into with the CPU (ANativeWindow_lock).
    runtime_sources += files('cpu_window.cpp')
    # android.media.MediaCodec native underside over media::CodecDecoder (zero-copy video decode).
    # Compiled whenever the GL path is, and guarded internally: the real body needs CodecDecoder,
    # which exists only with FFmpeg, and the file supplies a no-op registration otherwise. It must
    # not be gated here, because jvm_vm.cpp calls register_media_codec_natives under ACL_HAVE_GL
    # alone -- leaving the file out of a GL build without FFmpeg takes both definitions with it.
    runtime_sources += files('media_codec_jni.cpp')
    # MediaCodecList: advertise a4l's HW decoder to ExoPlayer's codec discovery (no FFmpeg dep).
    runtime_sources += files('media_codec_list_jni.cpp')
    # MediaMetadataRetriever: a media file's duration, size and rotation (FFmpeg, guarded inside).
    runtime_sources += files('media_metadata_retriever_jni.cpp')
  endif
  runtime_deps += jni_dep
  runtime_deps += meson.get_compiler('cpp').find_library('dl', required : false)
  # GLSurfaceView: jvm_vm.cpp registers the EGLImpl natives (gfx/egl10_jni.h) + drives
  # gfx::GlDevice, so it needs the EGL headers (the symbols come from gfx_lib at final link).
  if have_gl
    runtime_deps += egl_dep
  endif
endif

# Under the automotive profile the runtime drives the media bridge (Gate G1.5a),
# so it link_withs the host lib (built earlier); phone builds #if it out.
runtime_link = profile_automotive ? [host_media_lib, host_cal_lib] : []

module_libs += static_library(
  'acl_runtime',
  runtime_sources,
  include_directories : [config_inc, core_inc],
  dependencies : runtime_deps,
  link_with : runtime_link,
)

# acl-art-host (split-process ART, docs/split-process-art.md S1): the render/VM side that boots a
# runtime via the JNI Invocation API and forwards its output over acl_ipc. Built here as a glibc
# binary for x86 dev/CI (drives OpenJDK); the identical source rebuilds linux_bionic-arm64 in the
# AOSP tree for the Pi (stock bionic host ART). Needs jni.h + libdl + threads + acl_ipc.
if have_jni
  threads_dep = dependency('threads')
  art_host_exe = executable(
    'acl-art-host',
    files('art_host_main.cpp'),
    include_directories : [config_inc, core_inc],
    dependencies : [jni_dep, threads_dep,
                    meson.get_compiler('cpp').find_library('dl', required : false)],
    link_with : [ipc_lib],
    install : false,
    build_rpath : a4l_lib_rpath,
  )
endif
