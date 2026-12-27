# SPDX-License-Identifier: Apache-2.0
# Provenance: plan.md §2, §4 Phase 3, §A01.2 (pulled forward for media bridge). No GPL-3.0 sources.
#
# audio/ — the AudioTrack sink: a counting/null backend (always) plus a PipeWire
# backend that streams to the running daemon (built when libpipewire is present).
audio_sources = files('audio.cpp', 'audio_track.cpp', 'audio_record.cpp',
                      'tone_generator.cpp')
audio_deps = [fmt_dep]   # via log/log.h

if have_pipewire
  # PipeWire AudioTrack sink + the master-volume controller (default-sink tracking) and its
  # JNI seam backing org.acl.internal.AudioBridge → android.media.AudioManager.
  audio_sources += files('pipewire_sink.cpp', 'pipewire_source.cpp', 'pw_volume.cpp')
  audio_deps += [pw_dep]
endif
if have_pipewire or have_alsa
  # The AudioBridge seam: the master volume of whichever backend is in use.
  audio_sources += files('audio_jni.cpp')
  audio_deps += [jni_dep]  # jni.h only (calls go through the passed JNIEnv*)
endif


if have_alsa
  # The ALSA sink and source: audio on a system with no PipeWire daemon.
  audio_sources += files('alsa_sink.cpp', 'alsa_source.cpp', 'alsa_volume.cpp')
  audio_deps += [alsa_dep]
endif

audio_lib = static_library(
  'acl_audio',
  audio_sources,
  include_directories : [config_inc, core_inc],
  dependencies : audio_deps,
)
module_libs += audio_lib

# libsoundpool.so — a4l's replacement for the host-absent libsoundpool.so. android.media.SoundPool
# .<clinit> does System.loadLibrary("soundpool"); ART loads THIS and calls JNI_OnLoad, which binds
# a4l's SoundPool natives (FFmpeg decode + polyphonic mix through the audio Sink). FFmpeg is
# dlopen()'d at runtime (RTLD_LOCAL) — see soundpool.cpp — so its transitive OpenSSL never enters
# the global scope where it would clash with AOSP conscrypt's BoringSSL.
if have_ffmpeg
  # dlopen is in libdl before glibc 2.34.
  # threads: glibc before 2.34 has pthread_* in libpthread, and the link has no-undefined.
  sp_deps = [fmt_dep, jni_dep, cxx.find_library('dl', required : false), dependency('threads')] + ff_dep
  if have_pipewire
    sp_deps += pw_dep
  endif
  shared_library(
    'soundpool',
    files('soundpool.cpp'),
    include_directories : [config_inc, core_inc],
    link_with : [audio_lib, acl_log],
    dependencies : sp_deps,
    name_prefix : 'lib',
    # Not a library anything links: ART loads it by name. Beside a4l's other private
    # files and out of the linker's path; a4l opens it from there itself, before ART
    # asks for it by name (ACL_PKGLIBDIR, runtime/jvm_vm.cpp).
    install : true,
    install_dir : get_option('libdir') / 'a4l',
  )
endif

# Dev tool: record from the PipeWire input a4l would use and print the level, to check which
# microphone that is. Not gated by the permission store: it is not an app.
if have_pipewire
  executable(
    'acl-capture-probe',
    files('capture_probe_main.cpp'),
    include_directories : [config_inc, core_inc],
    link_with : [audio_lib, acl_log],
    dependencies : [fmt_dep, pw_dep],
    install : false,
    build_rpath : a4l_lib_rpath,
  )
endif

# A tone, a pause and the tone again through one sink: what run_audio_rest_test.py watches.
if have_pipewire
  audio_rest_probe_exe = executable(
    'acl-audio-rest-probe',
    files('audio_rest_probe_main.cpp'),
    include_directories : [config_inc, core_inc],
    link_with : [audio_lib, acl_log],
    dependencies : [fmt_dep, pw_dep],
    install : false,
    build_rpath : a4l_lib_rpath,
  )
endif

# Dev tool: print / set the host PipeWire master-output volume (the default sink), to verify the
# svc/audio → AudioManager mapping. Built only when PipeWire is present.
if have_pipewire
  executable(
    'acl-audio-probe',
    files('pw_volume_probe_main.cpp'),
    include_directories : [config_inc, core_inc],
    link_with : [audio_lib, acl_log],
    dependencies : [fmt_dep, pw_dep],
    install : false,
    build_rpath : a4l_lib_rpath,
  )
endif

if have_alsa
  # Dev tool: print the ALSA master volume a4l would use, and set it when given a value.
  executable(
    'acl-alsa-volume-probe',
    files('alsa_volume_probe_main.cpp'),
    include_directories : [config_inc, core_inc],
    link_with : [audio_lib, acl_log],
    dependencies : [fmt_dep, alsa_dep, dependency('threads')],
    install : false,
    build_rpath : a4l_lib_rpath,
  )
endif
