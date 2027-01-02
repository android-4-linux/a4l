# SPDX-License-Identifier: Apache-2.0
# Provenance: plan.md §5 (Tier A unit). No GPL-3.0 sources.
#
# Tier A unit tests (Catch2), one growing test binary. Catch2 is pulled via
# subprojects/catch2.wrap and falls back gracefully if unavailable so the
# skeleton still configures.
catch2_dep = dependency(
  'catch2-with-main',
  fallback : ['catch2', 'catch2_with_main_dep'],
  required : false,
  # A test dependency: `meson install` of a4l is not to install it, and its own
  # tests are not a4l's to build.
  default_options : ['install=false', 'tests=false'],
)

unit_test_sources = files(
  'smoke_test.cpp',
  'android_ids_test.cpp',
  'log_test.cpp',
  'ipc_test.cpp',
  'split_present_test.cpp',
  'back_gesture_test.cpp',
  'touch_pointer_test.cpp',
  'touch_resampler_test.cpp',
  'thread_pointer_test.cpp',
  'egl_attribs_test.cpp',
  'rs_blur_test.cpp',
  'backlight_test.cpp',
  'broker_test.cpp',
  'wired_as_wifi_test.cpp',
  'default_route_test.cpp',
  'modem_state_test.cpp',
  'wifi_bands_test.cpp',
  'split_validate_test.cpp',
  'remote_surface_test.cpp',
  'gl_hold_test.cpp',
  'vsync_cap_test.cpp',
  'test_fling_test.cpp',
  'video_geometry_test.cpp',
  'camera_profiles_test.cpp',
  'ime_content_test.cpp',
  'toplevel_bounds_test.cpp',
  'window_rotation_test.cpp',
  'accel_mount_test.cpp',
  'audio_track_test.cpp',
  'tone_generator_test.cpp',
  'audio_record_test.cpp',
  'file_recorder_test.cpp',
  'sound_player_test.cpp',
  'permission_test.cpp',
  'audio_codec_test.cpp',
  'timed_release_test.cpp',
  'read_hold_test.cpp',
  'motion_stats_test.cpp',
  'plane_dump_test.cpp',
  'plane_stats_test.cpp',
  'live_stack_test.cpp',
  'present_clock_test.cpp',
  'confine_test.cpp',
  'runtime_test.cpp',
  'debug_heap_test.cpp',
  'pkg_test.cpp',
  'art_profile_test.cpp',
  'time_zone_test.cpp',
  'jni_stamp_test.cpp',
  'runtime_dir_test.cpp',
  'gpu_options_test.cpp',
  'system_root_test.cpp',
  'keysym_text_test.cpp',
  'apk_stage_test.cpp',
  'apk_verify_test.cpp',
  'manifest_test.cpp',
  'dex_test.cpp',
  'ahardware_buffer_test.cpp',
  'buffer_queue_test.cpp',
  'gfx_test.cpp',
  'dmabuf_frame_test.cpp',
  'sw_frame_pool_test.cpp',
  'st_transform_test.cpp',
  'camera_focus_test.cpp',
  'camera_module_test.cpp',
  'camera_picture_test.cpp',
  'h264_color_test.cpp',
  'ff_open_test.cpp',
  'refresh_test.cpp',
)
# The location sources, which -Dlocation=disabled leaves out of the build.
if have_location
  unit_test_sources += files(
    'gpsd_tpv_test.cpp',
    'location_sources_test.cpp',
    'location_kalman_test.cpp',
    'nmea_sky_test.cpp',
  )
endif

# The ALSA sink and source exist only in a build with alsa-lib.
if have_alsa
  unit_test_sources += files('audio_alsa_test.cpp')
endif

# Automotive-only: the media bridge (hosts/media) is compiled out under the phone
# profile, so its unit tests only build when the profile is ON.
if profile_automotive
  unit_test_sources += files('media_bridge_test.cpp', 'cal_host_test.cpp')
endif

# Build-time fixtures for the pkg/ reader tests (no binaries committed to git).
# If python3 is unavailable the pkg tests SKIP at runtime (env var unset).
python3 = find_program('python3', required : false)
test_env = environment()
fixture_deps = []
if python3.found()
  # fixture.apk embeds a UTF-8 AXML AndroidManifest.xml (make_fixture_apk.py
  # imports make_axml.py, so declare it as a dependency for rebuilds).
  fixture_apk = custom_target(
    'fixture-apk',
    input : files('../fixtures/make_fixture_apk.py'),
    output : 'fixture.apk',
    command : [python3, '@INPUT@', '@OUTPUT@'],
    depend_files : files('../fixtures/make_axml.py'),
  )
  # Standalone UTF-16 AXML to exercise the UTF-16 string-pool decode path.
  axml_utf16 = custom_target(
    'axml-utf16',
    input : files('../fixtures/make_axml.py'),
    output : 'manifest_utf16.axml',
    command : [python3, '@INPUT@', '--utf16', '@OUTPUT@'],
  )
  # Minimal valid classes.dex for the dex/ parser and DEX->JVM converter tests.
  fixture_dex = custom_target(
    'fixture-dex',
    input : files('../fixtures/make_dex.py'),
    output : 'classes.dex',
    command : [python3, '@INPUT@', '@OUTPUT@'],
  )
  test_env.set('ACL_FIXTURE_APK', fixture_apk.full_path())
  test_env.set('ACL_AXML_UTF16', axml_utf16.full_path())
  test_env.set('ACL_FIXTURE_DEX', fixture_dex.full_path())
  fixture_deps = [fixture_apk, axml_utf16, fixture_dex]

  # Signed, mis-signed and tampered APKs for pkg/apk_verify (ADR-0009 C1). Keys are
  # generated at build time by the `openssl` command, so no key or binary is committed.
  # The APKs land in a directory beside the manifest, which is the declared output.
  openssl_prog = find_program('openssl', required : false)
  have_signed_apks = openssl_prog.found()
  if have_signed_apks
    signed_apks_dir = meson.current_build_dir() / 'signed-apks'
    signed_apks = custom_target(
      'signed-apks',
      input : files('../fixtures/make_signed_apks.py'),
      depend_files : files('../fixtures/make_axml.py'),
      output : 'signed-apks.manifest',
      command : [python3, '@INPUT@', signed_apks_dir, '@OUTPUT@'],
    )
    test_env.set('ACL_SIGNED_APKS_DIR', signed_apks_dir)
    test_env.set('ACL_SIGNED_APKS_MANIFEST', signed_apks.full_path())
    fixture_deps += signed_apks
  else
    warning('openssl not found; pkg/ signature tests will SKIP.')
  endif
else
  have_signed_apks = false
  warning('python3 not found; pkg/ fixture tests will SKIP.')
endif

# media::DmaCodec against a decoder made for the test; needs dmabuf-codec's interface header.
unit_test_deps = []
if have_dmabuf_codec
  unit_test_sources += files('dma_codec_test.cpp')
  unit_test_deps += [dmabuf_codec_dep]
endif

if catch2_dep.found()
  unit_tests = executable(
    'acl_unit_tests',
    unit_test_sources,
    include_directories : [config_inc, core_inc],
    link_with : module_libs,
    dependencies : [catch2_dep, fmt_dep, jni_dep] + unit_test_deps,
  )
  # `depends` ensures the fixture is built before the test runs.
  # Many wait on real time (a sound that plays, a device that goes idle): 37 s together.
  test('unit', unit_tests, env : test_env, depends : fixture_deps, timeout : 180)

  # The list of devices a4l closes before the process exits is the process's own, and once
  # it has begun closing it stays so: a sink opened after that is closed at once. Its test
  # runs in a process of its own, so that no other unit test opens a device after it.
  shutdown_test = executable(
    'acl_shutdown_test',
    files('shutdown_test.cpp'),
    include_directories : [config_inc, core_inc],
    link_with : module_libs,
    dependencies : [catch2_dep, fmt_dep, jni_dep] + unit_test_deps,
  )
  test('shutdown', shutdown_test, env : test_env)

  # A record logged while the process exits. A process of its own: it is the exit that is
  # tested.
  log_exit_test = executable(
    'acl_log_exit_test',
    files('log_exit_test.cpp'),
    include_directories : [config_inc, core_inc],
    link_with : module_libs,
    dependencies : [fmt_dep] + unit_test_deps,
  )
  test('log-exit', log_exit_test, env : test_env)

  # Isolated JVM integration test (one HotSpot VM per process). Built only when a
  # JDK (have_jni) and javac are available; otherwise it SKIPs at runtime.
  # Use the javac from the SAME java_home as the detected libjvm — a javac from a
  # newer JDK on PATH would emit class files the embedded (older) VM cannot load.
  javac = (have_jni and java_home != '') \
    ? find_program(java_home / 'bin' / 'javac', required : false) : disabler()
  if have_jni and javac.found()
    jvm_classes = custom_target(
      'jvm-fixture-classes',
      input : files('../fixtures/jvm/Main.java', '../fixtures/jvm/Boom.java',
                    '../fixtures/jvm/Runner.java'),
      output : 'jvm-classes',
      command : [javac, '-d', '@OUTPUT@', '@INPUT@'],
    )
    jvm_test_env = environment()
    jvm_test_env.set('ACL_JVM_CLASSES', jvm_classes.full_path())
    jvm_depends = [jvm_classes]
    # Also feed the DEX fixture so the test exercises the DEX->JVM path.
    if python3.found()
      jvm_test_env.set('ACL_FIXTURE_DEX', fixture_dex.full_path())
      jvm_depends += fixture_dex
    endif
    jvm_test = executable(
      'acl_jvm_test',
      files('jvm_test.cpp'),
      include_directories : [config_inc, core_inc],
      link_with : module_libs,
      dependencies : [catch2_dep, fmt_dep, jni_dep],
    )
    test('jvm-invoke', jvm_test, env : jvm_test_env, depends : jvm_depends)
  else
    message('JDK/javac not both available; skipping jvm-invoke integration test.')
  endif
else
  warning('Catch2 not available; skipping Tier A unit tests. ' +
          'Provide subprojects/catch2 (meson wrap install catch2) to enable.')
endif
