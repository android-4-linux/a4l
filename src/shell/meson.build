# SPDX-License-Identifier: Apache-2.0
# Provenance: plan.md §2 (shell/), §4. No GPL-3.0 sources.
#
# shell/ — CLI launcher, per-app data dirs, xdg desktop integration, portals.
# Builds the `a4l` executable, linking every native-core module library.
# Captured so the Tier B run-path integration test can exec the real binary.

# Bake in the staged framework boot classpath (framework/meson.build) as the default
# --framework, so `a4l run <apk>` resolves android.* without an explicit path. Empty
# when no JDK/javac built the framework.
shell_cpp_args = []
if framework_default_dir != ''
  shell_cpp_args += '-DACL_DEFAULT_FRAMEWORK="' + framework_default_dir + '"'
endif
if framework_android_jar != ''
  shell_cpp_args += '-DACL_DEFAULT_ANDROID_JAR="' + framework_android_jar + '"'
endif

acl_exe = executable(
  'a4l',
  files('main.cpp'),
  include_directories : [config_inc, core_inc],
  link_with : module_libs,
  dependencies : [fmt_dep, jni_dep],   # fmt via log/log.h; jni links libjvm when present
  cpp_args : shell_cpp_args,
  # Export the GL-context donor-%fs bridging seam so the dlopen'd libacl_gles_jni's gl* wrappers +
  # GLUtils (mixed Java-EGL/native-GL apps) can reach it. Per-symbol so the rest of the executable's
  # symbols stay unexported (no broad interposition surface).
  link_args : [
    '-Wl,--export-dynamic-symbol=acl_gl_run_on_donor',
    '-Wl,--export-dynamic-symbol=acl_gl_donor_route_get',
    '-Wl,--export-dynamic-symbol=acl_gl_donor_route_set',
    # The --split child's audio: libsoundpool.so's own copy of audio/ reaches the IPC channel
    # through these (wm/split_present.h).
    '-Wl,--export-dynamic-symbol=acl_split_audio_active',
    '-Wl,--export-dynamic-symbol=acl_split_audio_open',
    '-Wl,--export-dynamic-symbol=acl_split_audio_write',
    '-Wl,--export-dynamic-symbol=acl_split_audio_close',
    '-Wl,--export-dynamic-symbol=acl_split_audio_latency_us',
    # The devices to close before the process exits are one list: libsoundpool.so's copy of
    # log/shutdown.cpp adds its audio device to the executable's through these.
    '-Wl,--export-dynamic-symbol=acl_shutdown_add',
    '-Wl,--export-dynamic-symbol=acl_shutdown_remove',
    '-Wl,--export-dynamic-symbol=acl_shutdown_closing',
    '-Wl,--export-dynamic-symbol=acl_shutdown_close_all',
  ],
  # A copied a4l finds the shared libraries shipped beside it (a vendored libsdbus-c++, and a
  # board build's libc++) in a4l-lib/ next to it: tools/stage-a4l-libs.sh puts them there.
  build_rpath : '$ORIGIN/a4l-lib',
  install : true,
)
