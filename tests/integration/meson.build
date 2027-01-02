# SPDX-License-Identifier: Apache-2.0
# Provenance: plan.md §5 (Tier B headless integration). No GPL-3.0 sources.
#
# Tier B run-path integration: build a self-contained hello-world APK and exec the
# real `a4l` binary on it, asserting the whole CLI -> pkg -> manifest -> dex ->
# DEX/JVM -> JVM -> app-output vertical runs. Needs python3 (fixture) and a JDK
# (have_jni, so the jvm backend can execute); otherwise the test is skipped.
py3 = find_program('python3', required : false)

# Gate G2.c: the frameworks/base subsetting tool. Pure static analysis over a
# synthetic AOSP-shaped source tree — needs only python3 (no JVM), so it runs even
# where the JDK is absent.
if py3.found()
  test(
    'fw-extract',
    py3,
    args : [files('fw_extract_test.py'), files('../../tools/fw_extract.py'),
            meson.current_source_dir() / '../fixtures/fwsrc'],
    timeout : 60,
  )

  # tools/assemble-arm64-art.sh copies ICU's data and the tzdata module's files, its ICU zone
  # rules among them, into the arm64 ART tree. A stand-in AOSP tree; runs everywhere.
  test(
    'assemble-arm64-art',
    py3,
    args : [files('run_assemble_arm64_art_test.py'), meson.project_source_root()],
    timeout : 120,
  )

  # The bionic struct offsets the per-thread attach path needs (docs/ndk-scope.md). The no-AOSP
  # half runs everywhere and pins that a checkout-less build stays green; the measuring half runs
  # only where $ACL_AOSP_ROOT has bionic sources, and pins the slot ABI + struct bounds — a wrong offset
  # would not fail a build, it would corrupt a hand-built TCB.
  test(
    'bionic-offsets',
    py3,
    args : [files('bionic_offsets_test.py'), meson.project_source_root()],
    timeout : 300,
  )

  # The source stamp of the two JNI libraries Soong builds (tools/stamp_jni.py): the tool
  # agrees with the genrule's shell pipeline, every file of each directory is stamped, and
  # `a4l check-runtime` tells a current library from a stale and an unstamped one. Needs no
  # AOSP tree, so it runs in CI, where the libraries themselves cannot be built.
  # How the app broker comes to run: one to a socket, a socket passed in as systemd passes
  # one, the exit when idle, `a4l open` starting the broker that is not there, and with sdbus
  # the session bus starting it by name (a private dbus-daemon). No app and no AOSP tree, so
  # it runs in CI.
  test(
    'broker-activation',
    py3,
    args : [files('run_broker_activation_test.py'), acl_exe] + (have_sdbus ? ['--bus'] : []),
    depends : [acl_exe],
    timeout : 120,
    is_parallel : false,
  )

  test(
    'jni-stamp',
    py3,
    args : [files('jni_stamp_test.py'), meson.project_source_root(), acl_exe],
    timeout : 120,
  )

  # tools/stage-runtime.sh: one directory, one layout, of what a4l needs of an AOSP tree.
  # Without a tree it checks the refusals (no tree named, an unbuilt tree, a directory that is
  # not a runtime), which is what CI runs; with one it stages for this machine with a boot
  # image and checks the result and that damage to it is found. It writes a few hundred MB
  # under the temporary directory.
  test(
    'stage-runtime',
    py3,
    args : [files('stage_runtime_test.py'), meson.project_source_root()],
    timeout : 900,
    is_parallel : false,
  )

  # The bionic linker bootstraps in-process and a library it loads answers, on the
  # architecture a4l is built for (x86_64, or arm64 under qemu-user when cross built).
  # Needs a built AOSP; SKIPs (exit 77) without one.
  test(
    'ndk-bootstrap',
    py3,
    args : [files('run_ndk_bootstrap_test.py'), ndk_probe_exe, meson.project_source_root()],
    depends : [ndk_probe_exe],
    timeout : 300,
  )

  # Per-thread attach-as-bionic: a glibc-created thread, handed a hand-built bionic TCB, runs real
  # bionic code as itself (own TCB + pthread_internal_t + tid). Needs a staged bionic + the offsets
  # header; SKIPs (exit 77) when absent. See docs/ndk-scope.md.
  test(
    'ndk-attach',
    py3,
    args : [files('run_ndk_attach_test.py'), ndk_probe_exe, meson.project_source_root()],
    depends : [ndk_probe_exe],
    timeout : 300,
  )

  # a4l's own libandroid.so: the ALooper family, driven from a bionic .so that links it exactly as
  # a real engine does. Needs a staged bionic ($AOSP); SKIPs (exit 77) when absent.
  test(
    'ndk-libandroid',
    py3,
    args : [files('run_ndk_libandroid_test.py'), ndk_probe_exe, meson.project_source_root()],
    depends : [ndk_probe_exe],
    timeout : 300,
  )

  # a4l's own libmediandk.so: AMediaFormat, the AMEDIAFORMAT_KEY_* names, and an AMediaCodec
  # and an AMediaExtractor with no codec or container reader behind them yet, driven from a bionic .so that links it. Needs a staged bionic
  # ($AOSP); SKIPs (exit 77) when absent.
  test(
    'ndk-mediandk',
    py3,
    args : [files('run_ndk_mediandk_test.py'), ndk_probe_exe, meson.project_source_root()],
    depends : [ndk_probe_exe],
    timeout : 300,
  )

  # APK signature policy as the CLI exposes it (ADR-0009 C1): `a4l verify` and `a4l run` under
  # each --verify mode, a pinned signer and the environment seams, asserted on exit codes. Needs
  # the signed fixtures (openssl) and a libcrypto build; --vm=null keeps a VM out of it.
  if have_signed_apks and have_libcrypto
    test(
      'verify-policy',
      py3,
      args : [files('run_verify_policy_test.py'), acl_exe, signed_apks_dir, signed_apks],
      depends : [acl_exe, signed_apks],
      timeout : 120,
    )
  endif

  # `a4l run --split` (ADR-0009 C2): the broker admits the APK and starts the app process on the
  # verified copy. --vm=null keeps a VM and a display out of it. Without the GPU present path
  # (Vulkan + wcs) it asserts the refusal instead.
  if have_signed_apks and have_libcrypto
    test(
      'split-run',
      py3,
      args : [files('run_split_test.py'), acl_exe, signed_apks_dir,
              (have_vulkan and have_wcs) ? '1' : '0'],
      depends : [acl_exe, signed_apks],
      timeout : 120,
    )

    # Confinement of the --split app process (ADR-0009 C4). confine_plan prints the bubblewrap
    # plan a4l would use; the test runs a shell probe inside that sandbox and asserts on what it
    # can reach, then runs `a4l run --split` and checks the app process reports itself confined.
    # Skips where bubblewrap or unprivileged user namespaces are missing.
    confine_plan = executable(
      'confine_plan',
      files('confine_plan.cpp'),
      include_directories : [config_inc, core_inc],
      dependencies : [confine_dep],
    )
    test(
      'split-confine',
      py3,
      args : [files('run_confine_test.py'), acl_exe, confine_plan, signed_apks_dir,
              (have_vulkan and have_wcs) ? '1' : '0'],
      depends : [acl_exe, confine_plan, signed_apks],
      timeout : 180,
    )
  endif

  # a4l must not link OpenSSL, nor libsecret, which can bring it: it would shadow the BoringSSL host
  # ART loads into the same process (see src/pkg/crypto_dl.h, src/svc/keystore/secret_dl.h). The fault needs host ART, which CI lacks, so check the NEEDED list.
  readelf = find_program('readelf', required : false)
  if readelf.found()
    test(
      'no-linked-crypto',
      py3,
      args : [files('run_no_linked_crypto_test.py'), readelf.full_path(), acl_exe],
      depends : [acl_exe],
      timeout : 30,
    )
  endif

  # `a4l tone` manual audio-check command: run silent (ACL_AUDIO=null) so it is
  # deterministic and device-independent; asserts generation + frame accounting and
  # that it never hangs. Needs only the binary.
  test(
    'tone-cli',
    py3,
    args : [files('run_tone_test.py'), acl_exe],
    depends : [acl_exe],
    timeout : 30,
  )

  # ADR-0002 vendoring orchestrator (tools/vendor_framework.py): size + vendor +
  # MANIFEST logic verified against the synthetic AOSP fixture (no real checkout).
  test(
    'vendor-framework',
    py3,
    args : [files('vendor_framework_test.py'), files('../../tools/vendor_framework.py'),
            meson.current_source_dir() / '../fixtures/fwsrc',
            meson.current_build_dir() / 'vendor-tmp'],
    timeout : 60,
  )

  # Push-button: size the AOSP frameworks/base subset for a seed against the real
  # checkout ($ACL_AOSP_ROOT). Manual (not a gating test):
  #   ninja -C build framework-size            # default seed (android.util)
  #   tools/vendor_framework.py size --seed android.app,android.os --budget 400
  run_target(
    'framework-size',
    command : [py3, files('../../tools/vendor_framework.py'), 'size'],
  )
  # Size every package in the ADR-0002 vendoring plan in one pass (closure + shim
  # edges vs budget): ninja -C build framework-plan
  run_target(
    'framework-plan',
    command : [py3, files('../../tools/vendor_framework.py'), 'plan'],
  )
endif

# A stand-in systemd-networkd, for net-changes and net-timeout.
if have_sdbus
  # The stand-in notification daemon of notify-actions, mpris and sms-keeper.
  notify_stub = executable(
    'acl-notify-stub',
    files('notify_stub_main.cpp'),
    dependencies : [sdbus_dep],
    install : false,
  )
  networkd_stub = executable(
    'acl-networkd-stub',
    files('networkd_stub_main.cpp'),
    dependencies : [sdbus_dep],
    install : false,
  )
endif

# svc/modem follows a modem that comes, goes, roams and wants its PIN, as python-dbusmock plays
# ModemManager on a private bus. SKIPs without dbus-daemon or python-dbusmock.
if py3.found() and have_modem
  test(
    'modem',
    py3,
    args : [files('run_modem_test.py'), modem_probe],
    depends : [modem_probe],
    timeout : 180,
  )
  # The process that keeps a call an app makes: it can always be ended, and none is left.
  test(
    'call-keeper',
    py3,
    args : [files('run_call_keeper_test.py'), acl_exe],
    depends : [acl_exe],
    timeout : 180,
  )
  # All of it with the real ModemManager, in a sandbox with a modem that is played.
  test(
    'modem-real',
    py3,
    args : [files('run_modem_real_test.py'), acl_exe, modem_probe],
    depends : [acl_exe, modem_probe],
    timeout : 180,
  )
  # The same for the SMS a modem receives: each is passed on once, when it is complete.
  test(
    'sms',
    py3,
    args : [files('run_sms_test.py'), modem_probe],
    depends : [modem_probe],
    timeout : 120,
  )
  # The SMS that are sent, and the network's reports on them. The bus is the test's own: no
  # real modem is ever asked.
  test(
    'sms-send',
    py3,
    args : [files('run_sms_send_test.py'), modem_probe],
    depends : [modem_probe],
    timeout : 120,
  )
endif

# Zero-copy hardware video-decode path ([[flutter-texture-bridge]] M5): FFmpeg VAAPI decode ->
# DRM_PRIME dma-buf -> ahb_import (no copy) -> multi-plane NV12 EGLImage -> YUV->RGB sample. Generates
# a solid-color clip and asserts the probe recovers the color. SKIPs without ffmpeg/VAAPI/GL.
if py3.found() and have_gl and have_ffmpeg
  test(
    'video-decode-zerocopy',
    py3,
    args : [files('run_video_decode_test.py'), video_decode_probe],
    depends : [video_decode_probe],
    timeout : 120,
  )
  # A hardware-decoded picture on a compositor's video plane, read back off a screenshot:
  # four colors, 8-bit and 10-bit, straight to the compositor and across --split, under a
  # headless sway and a headless Weston, whichever are installed with their screenshot
  # tools. Needs one of them, an HEVC encoder in ffmpeg and a hardware HEVC decoder; SKIPs
  # otherwise, which includes CI. is_parallel off: it reads the screen.
  if is_variable('video_plane_probe')
    test(
      'video-plane-colors',
      py3,
      args : [files('run_video_plane_test.py'), video_plane_probe],
      depends : [video_plane_probe],
      timeout : 180,
      is_parallel : false,
    )
    # The same with a clip made with BT.709 that says so, where the compositor can be told
    # which matrix a frame wants (wp_color_representation: Weston, not sway 1.11).
    test(
      'video-plane-colors-said',
      py3,
      args : [files('run_video_plane_test.py'), video_plane_probe, 'said'],
      depends : [video_plane_probe],
      timeout : 180,
      is_parallel : false,
    )
    # The 8-bit and 10-bit clips decoded by FFmpeg in software, each frame copied into an
    # NV12 or P010 dma-buf on its way to the plane. Needs no hardware decoder.
    test(
      'video-plane-colors-software',
      py3,
      args : [files('run_video_plane_test.py'), video_plane_probe, 'software'],
      depends : [video_plane_probe],
      timeout : 180,
      is_parallel : false,
    )
  endif
  # The same checks on HEVC Main 10, which comes out as P010. Needs an HEVC encoder in ffmpeg
  # and a hardware decoder that does 10 bits; SKIPs otherwise.
  test(
    'video-decode-10bit',
    py3,
    args : [files('run_video_decode_test.py'), video_decode_probe, '10bit'],
    depends : [video_decode_probe],
    timeout : 120,
  )
  # Clips that say their matrix and range (BT.709 narrow, BT.601 full) read back right
  # through the converter: the GL import is told them. Needs an HEVC encoder in ffmpeg.
  test(
    'video-decode-said',
    py3,
    args : [files('run_video_decode_test.py'), video_decode_probe, 'said'],
    depends : [video_decode_probe],
    timeout : 120,
  )
  # 10 bits with no hardware device: each frame is copied into a P010 dma-buf.
  test(
    'video-decode-10bit-software',
    py3,
    args : [files('run_video_decode_test.py'), video_decode_probe, '10bit'],
    depends : [video_decode_probe],
    env : ['ACL_HWDEC_DEVICE=none'],
    timeout : 120,
  )
  # 12-bit, 4:2:2 and 4:4:4 in software: each frame is copied into NV12 or P010 with its
  # chroma made 4:2:0. Needs libx265 and libx264 in ffmpeg.
  test(
    'video-decode-chroma-software',
    py3,
    args : [files('run_video_decode_test.py'), video_decode_probe, 'chroma'],
    depends : [video_decode_probe],
    env : ['ACL_HWDEC_DEVICE=none'],
    timeout : 180,
  )
  # Both depths with GStreamer's installed decoder as the packet engine.
  if have_gst
    test(
      'video-decode-gst',
      py3,
      args : [files('run_video_decode_test.py'), video_decode_probe],
      depends : [video_decode_probe],
      env : ['ACL_VIDEO_BACKEND=gst'],
      timeout : 120,
    )
    test(
      'video-decode-vp9-gst',
      py3,
      args : [files('run_video_decode_test.py'), video_decode_probe, 'vp9'],
      depends : [video_decode_probe],
      env : ['ACL_VIDEO_BACKEND=gst'],
      timeout : 120,
    )
    test(
      'video-decode-said-gst',
      py3,
      args : [files('run_video_decode_test.py'), video_decode_probe, 'said'],
      depends : [video_decode_probe],
      env : ['ACL_VIDEO_BACKEND=gst'],
      timeout : 120,
    )
    test(
      'video-decode-10bit-gst',
      py3,
      args : [files('run_video_decode_test.py'), video_decode_probe, '10bit'],
      depends : [video_decode_probe],
      env : ['ACL_VIDEO_BACKEND=gst'],
      timeout : 120,
    )
    # The same with GStreamer's VA decoders ranked out, which leaves a software decoder
    # where no other hardware one is installed: its 10-bit frames are copied into P010.
    test(
      'video-decode-10bit-gst-software',
      py3,
      args : [files('run_video_decode_test.py'), video_decode_probe, '10bit'],
      depends : [video_decode_probe],
      env : ['ACL_VIDEO_BACKEND=gst', 'GST_PLUGIN_FEATURE_RANK=vah265dec:NONE,vah264dec:NONE'],
      timeout : 120,
    )
    # The same through GStreamer's software decoder (gst-libav's).
    test(
      'video-decode-chroma-gst-software',
      py3,
      args : [files('run_video_decode_test.py'), video_decode_probe, 'chroma'],
      depends : [video_decode_probe],
      env : ['ACL_VIDEO_BACKEND=gst', 'ACL_HWDEC_DEVICE=none',
             'GST_PLUGIN_FEATURE_RANK=vah265dec:NONE,vah264dec:NONE'],
      timeout : 180,
    )
  endif
  # The same checks with no hardware device, so the decoder returns frames in system memory
  # and each is copied into an NV12 dma-buf (gfx::SwFramePool). Needs a render node for gbm.
  test(
    'video-decode-software',
    py3,
    args : [files('run_video_decode_test.py'), video_decode_probe],
    depends : [video_decode_probe],
    env : ['ACL_HWDEC_DEVICE=none'],
    timeout : 120,
  )
  # android.media.MediaCodec native underside end-to-end ([[flutter-texture-bridge]] M5): a real
  # MediaCodec decodes H.264 into an ImageReader Surface via a4l's zero-copy CodecDecoder (the path
  # video_player_android drives). Needs the vendored framework (run-apk.sh) + the AOSP toolchain +
  # ffmpeg + VAAPI; SKIPs otherwise.
  if framework_android_jar != ''
    test(
      'media-codec-decode',
      py3,
      args : [files('run_media_codec_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
    )
    # The same MediaCodec checks with GStreamer's installed decoder as the engine, the route to
    # a hardware decoder FFmpeg does not reach. is_parallel off: the hardware decode tests
    # fail one another when the machine is loaded.
    if have_gst
      test(
        'media-codec-decode-gst',
        py3,
        args : [files('run_media_codec_test.py'), acl_exe, framework_android_jar],
        depends : [acl_exe],
        env : ['ACL_VIDEO_BACKEND=gst'],
        is_parallel : false,
        timeout : 300,
      )
    endif
    # And with dmabuf-codec's engines, which drive a hardware decoder directly: V4L2 or OpenMAX
    # on a board, VA-API on a desktop. SKIPs where the machine has none of them.
    if have_dmabuf_codec
      test(
        'media-codec-decode-dma',
        py3,
        args : [files('run_media_codec_test.py'), acl_exe, framework_android_jar],
        depends : [acl_exe],
        env : ['ACL_VIDEO_BACKEND=dma'],
        is_parallel : false,
        timeout : 300,
      )
    endif
    # A SurfaceView whose pictures the app writes with the CPU (ANativeWindow_lock), read off
    # a headless Weston's screen. Needs what native-egl-under-views needs; SKIPs otherwise,
    # which includes CI. is_parallel off: it reads the screen.
    test(
      'cpu-window',
      py3,
      args : [files('run_cpu_window_test.py'), acl_exe, meson.project_source_root(),
              framework_android_jar],
      depends : [acl_exe],
      timeout : 150,
      is_parallel : false,
    )
    # A SurfaceView in a container that lays its children out itself, as Jetpack Compose
    # does: it keeps its surface through a resize. Needs host ART, Weston's kiosk shell and a
    # render node; SKIPs otherwise, which includes CI.
    test(
      'surface-kept',
      py3,
      args : [files('run_surface_kept_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 120,
      is_parallel : false,
    )
    # A SurfaceView that an engine draws GL into, under the app's other views and in its
    # second Activity: the picture is read off a headless Weston's screen, under a banner
    # view, the right way up, with the render thread held to a swap a refresh. Run a
    # second time with the views in a compositing layer, which the view's hole has to get
    # through. Needs host ART, Weston's kiosk shell and weston-screenshooter, and a render
    # node; SKIPs otherwise, which includes CI. is_parallel off: it reads the screen.
    test(
      'gl-surfaceview-under-views',
      py3,
      args : [files('run_gl_surfaceview_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 240,
      is_parallel : false,
    )
    # An app whose launcher is android.app.NativeActivity: its library's lifecycle, its
    # window drawn with EGL, and a touch through its AInputQueue. Needs a built bionic and
    # the AOSP clang as well; SKIPs otherwise. is_parallel off: it reads the screen.
    test(
      'native-activity',
      py3,
      args : [files('run_native_activity_test.py'), acl_exe],
      depends : [acl_exe],
      timeout : 240,
      is_parallel : false,
    )
    # The certificate an app is signed with, as the app sees it: PackageInfo.signatures,
    # signingInfo and hasSigningCertificate, for an APK signed here with scheme v2, for an
    # unsigned one, and for one whose signed original ACL_APK_SIGNED names. Needs what
    # gl-surfaceview-under-views needs, and openssl; SKIPs otherwise, which includes CI.
    test(
      'signing-certificates',
      py3,
      args : [files('run_signing_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 240,
      is_parallel : false,
    )
    # Path.approximate as Android gives it: a path's own points, a curve halved only as far
    # as the error asked for needs, every contour walked. Android builds PathInterpolator on
    # it, and the 121 easing curves with control points on a tenth all make one; a4l's
    # even steps along the first contour had one step back in x where a curve is level at
    # an end. Needs what gl-surfaceview-under-views needs; SKIPs otherwise, which includes
    # CI.
    test(
      'path-approximate',
      py3,
      args : [files('run_path_approximate_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 240,
      is_parallel : false,
    )
    # Views drawn into a compositing layer of their own (LAYER_TYPE_HARDWARE,
    # RenderNode.setUseCompositingLayer): what one erases with DST_OUT is erased from its
    # layer and not from the window under it, a layer's paint is applied, and a layer is
    # its node's size. Read off a headless Weston's screen. Needs what
    # gl-surfaceview-under-views needs; SKIPs otherwise, which includes CI. is_parallel
    # off: it reads the screen.
    test(
      'compositing-layer',
      py3,
      args : [files('run_compositing_layer_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 240,
      is_parallel : false,
    )
    # A character the Paint's typeface has no glyph for (the katakana middle dot, in
    # Roboto) is measured and drawn from a fallback font: one named by ACL_FONT_FALLBACK,
    # and one the host's fontconfig finds. Also a String with a character past ASCII
    # measures as its char[] does. Needs what gl-surfaceview-under-views needs and the
    # AOSP tree's noto-fonts; SKIPs otherwise, which includes CI.
    test(
      'font-fallback',
      py3,
      args : [files('run_font_fallback_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 240,
      is_parallel : false,
    )
    # An app's networkSecurityConfig: its own CA is trusted for the host it names, and no
    # other; plain HTTP likewise. Needs what font-fallback needs, aapt2 and openssl; SKIPs
    # otherwise, which includes CI.
    test(
      'network-security',
      py3,
      args : [files('run_network_security_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 240,
      is_parallel : false,
    )
    # An Activity with a translucent theme over another, a card over a map: the one
    # underneath shows through, paused and not stopped, with its GL view's surface, and is
    # resumed when the one over it finishes. Read off a headless Weston's screen and the
    # fixture's lifecycle log. Needs what gl-surfaceview-under-views needs; SKIPs
    # otherwise, which includes CI. is_parallel off: it reads the screen.
    test(
      'translucent-activity',
      py3,
      args : [files('run_translucent_activity_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # Activity.recreate(): a splash screen replaced by the real Activity, state and a kept
    # object carried over, and one made again under an Activity it waits for a result from.
    # Starts a headless Weston for itself. Needs host ART; SKIPs otherwise, which includes CI.
    # is_parallel off: it reads the screen.
    test(
      'activity-recreate',
      py3,
      args : [files('run_activity_recreate_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # The keyboard goes to a Dialog over the Activity: typing fills the dialog's field, and
    # Back cancels the dialog, not the Activity. Starts a headless Weston for itself. Needs
    # host ART; SKIPs otherwise, which includes CI.
    test(
      'dialog-keys',
      py3,
      args : [files('run_dialog_keys_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # A Dialog shown again after a dismiss has its views attached again. Starts a headless
    # Weston for itself. Needs host ART; SKIPs otherwise, which includes CI.
    test(
      'dialog-reshow',
      py3,
      args : [files('run_dialog_reshow_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # Touch mode: on at the start, off at a key that moves the focus, on at a touch. Starts
    # a headless Weston for itself. Needs host ART; SKIPs otherwise, which includes CI.
    test(
      'touch-mode',
      py3,
      args : [files('run_touch_mode_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # The SMS role: asked for with createRequestRoleIntent, it brings the SMS permissions.
    # Starts a headless Weston for itself. Needs host ART; SKIPs otherwise, which includes CI.
    test(
      'sms-role',
      py3,
      args : [files('run_sms_role_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # Android's SMS store: the modem's received SMS are in content://sms once, the default SMS
    # app writes it, another app only reads. Starts a headless Weston and a private D-Bus for
    # itself. Needs host ART and python-dbusmock; SKIPs otherwise, which includes CI.
    test(
      'sms-store',
      py3,
      args : [files('run_sms_store_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # The SMS that come while the default SMS app does not run: the broker keeps them and
    # the app is given each once when it starts (#695). Starts a headless Weston, a private
    # bus and a mocked ModemManager for itself. Needs host ART and python-dbusmock; SKIPs
    # otherwise, which includes CI.
    test(
      'sms-keeper',
      py3,
      args : [files('run_sms_keeper_test.py'), acl_exe, framework_android_jar]
             + (have_sdbus ? [notify_stub] : []),
      depends : [acl_exe] + (have_sdbus ? [notify_stub] : []),
      timeout : 300,
      is_parallel : false,
    )
    # Back is given to the app as a key first: an Activity that takes it is not finished.
    # Starts a headless Weston for itself. Needs host ART; SKIPs otherwise, which includes CI.
    test(
      'back-key',
      py3,
      args : [files('run_back_key_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # An app's own showSoftInput for the focused field reaches a4l, and so does its hide.
    # Starts a headless Weston for itself. Needs host ART; SKIPs otherwise, which includes CI.
    test(
      'soft-input',
      py3,
      args : [files('run_soft_input_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # The window gets its full size back when the keyboard goes, also when an app shows and
    # hides it while busy. Needs host ART and a render node; SKIPs otherwise, which includes CI.
    if have_wcs and wayland_server_dep.found() and find_program('wayland-scanner', required : false).found()
      test(
        'keyboard-size',
        py3,
        args : [files('run_keyboard_size_test.py'), acl_exe, framework_android_jar,
                keyboard_compositor],
        depends : [acl_exe, keyboard_compositor],
        timeout : 300,
        is_parallel : false,
      )
      test(
        'keyboard-missed',
        py3,
        args : [files('run_keyboard_size_test.py'), acl_exe, framework_android_jar,
                keyboard_compositor, 'miss'],
        depends : [acl_exe, keyboard_compositor],
        timeout : 300,
        is_parallel : false,
      )
      test(
        'keyboard-asked',
        py3,
        args : [files('run_keyboard_asked_test.py'), acl_exe, framework_android_jar,
                keyboard_compositor],
        depends : [acl_exe, keyboard_compositor],
        timeout : 300,
        is_parallel : false,
      )
    endif
    # A ViewGroup with a LayoutTransition finishes a change, in an Activity and
    # in a Dialog: the window starts the transition when it draws. Needs Weston,
    # a render node and the host ART; SKIPs otherwise, which includes CI.
    test(
      'layout-transition',
      py3,
      args : [
        files('run_layout_transition_test.py'),
        acl_exe,
        framework_android_jar,
      ],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # A screen that takes the app's links passes one on to the main screen with
    # FLAG_ACTIVITY_CLEAR_TOP from its onStart, then from its onResume: the main screen is
    # given each link, and the cleared screen gets no call after onDestroy and is not put on
    # screen. Starts a headless Weston for itself. Needs host ART; SKIPs otherwise, which
    # includes CI.
    test(
      'link-hop',
      py3,
      args : [files('run_link_hop_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # An app's own screen started by an action it made up, one that holds a method of a later
    # Android. SKIPs without a host ART build, Weston or a render node.
    test(
      'own-action',
      py3,
      args : [files('run_own_action_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # A screen started with NEW_TASK | CLEAR_TASK that starts the home screen from its own
    # onCreate and finishes: the earlier screens go, the home screen stays. Needs what
    # link-hop needs; SKIPs otherwise, which includes CI.
    # `a4l run --process=:two` reports the app's process name as "<package>:two" and
    # makes only the provider the manifest puts there; the main run makes both. In the
    # background, so no compositor. Needs a host ART build; SKIPs otherwise.
    test(
      'process-name',
      py3,
      args : [files('run_process_name_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # The first Activity is in a dex file the app's own Application adds, and is made by its
    # AppComponentFactory.
    test(
      'late-activity',
      py3,
      args : [files('run_late_activity_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
    )
    # The framework's own fragments and loaders go with their Activity.
    test(
      'framework-fragment',
      py3,
      args : [files('run_framework_fragment_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
    )
    test(
      'clear-task-hop',
      py3,
      args : [files('run_clear_task_hop_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # The same start of the singleTop screen that is on top: a new one is made.
    test(
      'clear-task-again',
      py3,
      args : [files('run_clear_task_hop_test.py'), acl_exe, framework_android_jar, 'again'],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # The same start of a singleInstance screen, which has a task of its own.
    test(
      'clear-task-own-task',
      py3,
      args : [files('run_clear_task_hop_test.py'), acl_exe, framework_android_jar, 'own-task'],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # How the first Activity starts: the flags of its Intent, and no step more once it has
    # finished. Needs what clear-task-hop needs; SKIPs otherwise.
    test(
      'first-start',
      py3,
      args : [files('run_first_start_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # An app whose last Activity finishes while a Service it started runs on: the app lives on,
    # the Service's screen shows, and the app ends when the Service stops. Needs what
    # clear-task-hop needs; SKIPs otherwise.
    test(
      'service-holds-app',
      py3,
      args : [files('run_service_holds_app_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # android.media.MediaRecorder: a voice message, a pause, limits, each kind of file, and calls
    # in the wrong order. Needs what clear-task-hop needs and FFmpeg; SKIPs otherwise.
    test(
      'media-recorder',
      py3,
      args : [files('run_media_recorder_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # android.media.MediaPlayer, on what MediaRecorder made.
    test(
      'media-player',
      py3,
      args : [files('run_media_recorder_test.py'), acl_exe, framework_android_jar, 'player'],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # An app that starts its next Activity a moment after its last one finished: it is shown, and
    # the app ends once no more come. Needs what clear-task-hop needs; SKIPs otherwise.
    test(
      'late-start',
      py3,
      args : [files('run_late_start_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # An app bundle with its launcher, components and their code in a feature split. Needs what
    # clear-task-hop needs; SKIPs otherwise.
    test(
      'feature-split',
      py3,
      args : [files('run_feature_split_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # A SurfaceView that asks to be over its window and is clear where it draws nothing,
    # in a translucent Activity (a Flutter screen with a clear background): the screen
    # underneath shows there, read off a headless Weston's screen. Needs what
    # gl-surfaceview-under-views needs; SKIPs otherwise, which includes CI. is_parallel
    # off: it reads the screen.
    test(
      'surface-on-top',
      py3,
      args : [files('run_surface_on_top_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 240,
      is_parallel : false,
    )
    # Two SurfaceViews drawn into with GL on one screen, as a video call has: both pictures, one
    # over the other, read off a headless Weston's screen. Needs what surface-on-top needs;
    # SKIPs otherwise, which includes CI. is_parallel off: it reads the screen.
    test(
      'two-surfaces',
      py3,
      args : [files('run_two_surfaces_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 180,
      is_parallel : false,
    )
    # Two videos in one window, one shown at a time while both decoders go on: only the shown
    # view's frames may reach the video plane, read off a headless Weston's screen. Needs what
    # two-surfaces needs and ffmpeg; SKIPs otherwise, which includes CI. is_parallel off: it
    # reads the screen.
    test(
      'two-videos',
      py3,
      args : [files('run_two_videos_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 180,
      is_parallel : false,
    )
    # A screen drawn by an engine through native EGL, opened from an app's own views (a
    # Flutter screen in an app built of views): the engine gets a pbuffer and a window on
    # the view, makes the window again eight times, and its picture is read off a headless
    # Weston's screen under a banner view. Needs what gl-surfaceview-under-views needs and a
    # built bionic; SKIPs otherwise, which includes CI. is_parallel off: it reads the screen.
    # An app of views whose native code gets the EGL display in onCreate (as WebView's GL
    # setup does), under ivi-shell: the GL session a4l makes for it and the view tree's
    # window must not both ask for the configured ivi surface id. Starts a headless Weston
    # with ivi-shell for itself. Needs host ART, a built bionic and Weston's development
    # files; SKIPs otherwise, which includes CI.
    test(
      'ivi-early-egl',
      py3,
      args : [files('run_ivi_early_egl_test.py'), acl_exe, meson.project_source_root(),
              framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
    )
    # A view of Android's between the pictures of an engine, as Flutter shows a web page.
    # Starts a headless Weston for itself. Needs host ART and a built bionic; SKIPs
    # otherwise, which includes CI.
    test(
      'engine-platform-view',
      py3,
      args : [files('run_engine_platform_view_test.py'), acl_exe, meson.project_source_root(),
              framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
    )
    # A GL engine laid out as Unity's: a loader library that links no GL opens the engine
    # library with dlopen, and the engine draws into a plain SurfaceView inside a
    # com.unity3d.player.UnityPlayer view. Starts a headless Weston for itself. Needs host
    # ART and a built bionic; SKIPs otherwise, which includes CI.
    test(
      'engine-loader',
      py3,
      args : [files('run_engine_loader_test.py'), acl_exe, meson.project_source_root(),
              framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    test(
      'native-egl-under-views',
      py3,
      args : [files('run_native_egl_test.py'), acl_exe, meson.project_source_root(),
              framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # An app's window opened again and again, drawn with OpenGL ES, with the app's own use of
    # EGL in between. Needs host ART, Weston and a render node; SKIPs otherwise.
    test(
      'window-again',
      py3,
      args : [files('run_window_again_test.py'), acl_exe, meson.project_source_root(),
              framework_android_jar],
      depends : [acl_exe],
      timeout : 120,
      is_parallel : false,
    )
    # An app's second process draws into a SurfaceView of its first, as a browser's GPU process
    # does: on the screen, through a resize, a crash and a hidden view (#571). Needs what
    # native-egl-under-views needs; SKIPs otherwise, which includes CI.
    test(
      'remote-surface',
      py3,
      args : [files('run_remote_surface_test.py'), acl_exe, meson.project_source_root(),
              framework_android_jar],
      depends : [acl_exe],
      timeout : 420,
      is_parallel : false,
    )
    # A GLSurfaceView's context made current by Java's EGL, used by the app's native GL on
    # the GL thread, as a game's renderer does: the version string, frames, and green on the
    # screen. Needs what native-egl-under-views needs; SKIPs otherwise, which includes CI.
    test(
      'gl-surfaceview-native-gl',
      py3,
      args : [files('run_gl_native_test.py'), acl_exe, meson.project_source_root(),
              framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # The same app with ACL_SURFACEVIEW=plane: on the View-tree present with its GL on the
    # plane, so the banner view over the picture is drawn, as a game's text field over its
    # screen must be. SKIPs where gl-surfaceview-native-gl does.
    test(
      'gl-surfaceview-native-gl-plane',
      py3,
      args : [files('run_gl_native_test.py'), acl_exe, meson.project_source_root(),
              framework_android_jar, '--plane'],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # A plain SurfaceView with a render thread that sets EGL up through android.opengl.EGL14
    # and makes its window surface on the view's Surface, as a map view does. On the plane.
    test(
      'gl-surfaceview-native-gl-egl14',
      py3,
      args : [files('run_gl_native_test.py'), acl_exe, meson.project_source_root(),
              framework_android_jar, '--egl14'],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # Offscreen GL through android.opengl.EGL14 on the default display, as a player's
    # placeholder surface sets it up, where Mesa's default platform has no server running and
    # where there is no display server at all. Needs host ART, Mesa and a render node; SKIPs
    # otherwise, which includes CI.
    test(
      'egl14-offscreen',
      py3,
      args : [files('run_egl14_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
    )
    # Video sampled in the app's own GL: a fixture decodes an H.264 clip onto
    # new Surface(new SurfaceTexture(tex)), calls updateTexImage on each frame and draws the
    # external texture through getTransformMatrix, then reads the picture back. Needs host ART,
    # ffmpeg and a render node; SKIPs otherwise, which includes CI.
    test(
      'surface-texture-gl',
      py3,
      args : [files('run_surface_texture_gl_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # The same with the GL context made and used by native code, as a browser does.
    test(
      'surface-texture-gl-native',
      py3,
      args : [files('run_surface_texture_gl_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      env : ['ACL_TEST_STGL_NATIVE=1'],
      timeout : 300,
      is_parallel : false,
    )
    # Bitmaps given to GL by GLUtils: premultiplied, and in the Bitmap's own format.
    test(
      'glutils-bitmap',
      py3,
      args : [files('run_glutils_bitmap_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 180,
      is_parallel : false,
    )
    # The same through GStreamer's software decoder (the hardware ones ranked out), whose
    # frames are copied: FFmpeg's avdec_h264 leaves the clip's left crop to the consumer.
    test(
      'surface-texture-gl-gst-software',
      py3,
      args : [files('run_surface_texture_gl_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      env : ['ACL_VIDEO_BACKEND=gst',
             'GST_PLUGIN_FEATURE_RANK=vah264dec:0,vaapih264dec:0,v4l2slh264dec:0,v4l2h264dec:0'],
      timeout : 300,
      is_parallel : false,
    )
    # The same with an HEVC Main 10 clip: the decoder's 10-bit frames (P010, or P030 on a Pi 5)
    # bound to the app's texture as they are.
    test(
      'surface-texture-gl-hevc10',
      py3,
      args : [files('run_surface_texture_gl_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      env : ['ACL_TEST_VIDEO_CODEC=hevc10'],
      timeout : 300,
      is_parallel : false,
    )
    # The app's own Services, run in its process: bound, started, stopped with stopSelfResult,
    # a binding that waits for a start, a foreground Service; another app's service refused.
    # Starts a headless Weston for itself. Needs host ART; SKIPs otherwise, which includes CI.
    test(
      'app-service',
      py3,
      args : [files('run_app_service_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
    )
    # The desktop's permission store, and its dialog, for the tests below.
    permission_stub = []
    if have_sdbus
      permission_stub = executable(
        'acl-permission-stub',
        files('permission_stub_main.cpp'),
        dependencies : [sdbus_dep],
        install : false,
      )
    endif
    # Jobs run in the app's process, and PackageInstaller sessions stage, check and install
    # APKs into a4l's package directory. Starts a headless Weston for itself. Needs host ART
    # and the AOSP tree's apksigner and test keys; SKIPs otherwise, which includes CI.
    test(
      'install-session',
      py3,
      args : [files('run_install_session_test.py'), acl_exe, framework_android_jar,
              permission_stub],
      depends : [acl_exe, permission_stub],
      env : ['ACL_TEST_DESKTOP_ENTRY=' + (have_desktop_entry ? '1' : '0')],
      timeout : 420,
    )
    # A notification with a large icon and an action reaches the notification daemon, and the
    # action comes back. Runs a private session bus with a stand-in daemon on it, and a headless
    # Weston. Needs host ART and sdbus-c++; SKIPs otherwise, which includes CI.
    if have_sdbus
      test(
        'notify-actions',
        py3,
        args : [files('run_notify_test.py'), acl_exe, framework_android_jar, notify_stub],
        depends : [acl_exe, notify_stub],
        timeout : 300,
      )
      test(
        'notify-refused',
        py3,
        args : [files('run_notify_test.py'), acl_exe, framework_android_jar, notify_stub,
                'refuses'],
        depends : [acl_exe, notify_stub],
        timeout : 300,
      )
      test(
        'notify-quiet-entry',
        py3,
        args : [files('run_notify_test.py'), acl_exe, framework_android_jar, notify_stub,
                'quiet-entry'],
        depends : [acl_exe, notify_stub],
        timeout : 300,
      )
      # What an app reads from TelephonyManager and is told by its callbacks follows the
      # host's modem, which python-dbusmock plays on a private system bus. Needs host ART;
      # SKIPs otherwise, which includes CI.
      if have_modem
        test(
          'modem-app',
          py3,
          args : [files('run_modem_app_test.py'), acl_exe, framework_android_jar],
          depends : [acl_exe],
          timeout : 300,
        )
      endif
      # An app follows the calls of such a modem, and is told who calls only if it may know.
      if have_modem
        test(
          'calls-app',
          py3,
          args : [files('run_calls_app_test.py'), acl_exe, framework_android_jar],
          depends : [acl_exe],
          timeout : 300,
        )
      endif
      # An app that may makes calls by such a modem; one that may not does not, and a call ends
      # with the app that made it.
      if have_modem
        test(
          'call-make-app',
          py3,
          args : [files('run_call_make_app_test.py'), acl_exe, framework_android_jar],
          depends : [acl_exe],
          timeout : 300,
        )
      endif
      # The SMS such a modem receives reach an app that may read them, as they were sent, and
      # no other. Needs host ART; SKIPs otherwise, which includes CI.
      if have_modem
        test(
          'sms-app',
          py3,
          args : [files('run_sms_app_test.py'), acl_exe, framework_android_jar],
          depends : [acl_exe],
          timeout : 400,
        )
      endif
      # An app that may sends SMS by such a modem and is told the results; one that may not,
      # and one that sends too many or to a short number, does not.
      if have_modem
        test(
          'sms-send-app',
          py3,
          args : [files('run_sms_send_app_test.py'), acl_exe, framework_android_jar],
          depends : [acl_exe],
          timeout : 400,
        )
      endif
      # An app's network callbacks, its requests and CONNECTIVITY_ACTION follow the host's
      # network as it comes, changes and goes. Runs a private system bus with the stand-in
      # networkd on it, and a headless Weston. Needs host ART; SKIPs otherwise, which includes
      # CI.
      test(
        'net-changes',
        py3,
        args : [files('run_net_changes_test.py'), acl_exe, framework_android_jar, networkd_stub],
        depends : [acl_exe, networkd_stub],
        timeout : 300,
      )
    endif
    # tools/desktop-entry.sh writes and removes an APK's desktop entry: its keys, a label and a
    # launch command that need escaping, and a file a4l did not write left alone. Needs host
    # ART; SKIPs otherwise, which includes CI.
    test(
      'desktop-entry',
      py3,
      args : [files('run_desktop_entry_test.py'), acl_exe],
      depends : [acl_exe],
      timeout : 600,
    )
    # `a4l run --service` hosts a media browser service that is not one by class: its base
    # is Service and it hands out an inner MediaBrowserService's binder, as androidx's does
    # under another name with R8. Needs host ART; SKIPs otherwise, which includes CI.
    test(
      'media-host',
      py3,
      args : [files('run_media_host_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
    )
    # An app's MediaSession is an MPRIS player on the session bus: its track, picture,
    # position and playback state, and Pause, Play, Next and SetPosition back to the session;
    # and the session's own notification is held back while the player is on the bus. Runs a
    # private session bus with a stand-in notification daemon and a headless Weston, and acts
    # as the desktop with gdbus.
    # Needs host ART and sdbus-c++; SKIPs otherwise, which includes CI.
    if have_sdbus
      test(
        'mpris',
        py3,
        args : [files('run_mpris_test.py'), acl_exe, framework_android_jar, notify_stub],
        depends : [acl_exe, notify_stub],
        timeout : 300,
      )
    endif
    # The microphone permission follows the desktop's permission store: denied while the
    # store has no entry for the app, granted a moment after it says yes, at every place an
    # app reads it. And the user is asked where the store has no answer (permission-ask), an
    # approximate position is all an app can get that may ask for no more (permission-area),
    # and apps from before a4l asked are asked about (permission-before).
    # Runs a private session bus with a stand-in store and a headless Weston.
    # Needs host ART and sdbus-c++; SKIPs otherwise, which includes CI.
    if have_sdbus
      foreach t : [['permission-store', []], ['permission-ask', ['ask']],
                   ['permission-area', ['area']], ['permission-before', ['before']],
                   ['permission-opened', ['opened']]]
        test(
          t[0],
          py3,
          args : [files('run_permission_test.py'), acl_exe, framework_android_jar,
                  permission_stub] + t[1],
          depends : [acl_exe, permission_stub],
          timeout : 300,
        )
      endforeach
    endif
    # A file to open, a place to save one, several, and a cancel go to the build's file
    # chooser and come back to the app as files it reads and writes. For portal: a private
    # session bus with a stand-in portal on it; for zenity: a stand-in zenity. And a
    # headless Weston. Needs host ART, and sdbus-c++ for portal; SKIPs otherwise, which
    # includes CI.
    if get_option('file_chooser') == 'zenity'
      test(
        'file-chooser',
        py3,
        args : [files('run_file_chooser_test.py'), acl_exe, framework_android_jar, 'zenity'],
        depends : [acl_exe],
        timeout : 300,
      )
    elif have_sdbus
      file_chooser_stub = executable(
        'acl-file-chooser-stub',
        files('file_chooser_stub_main.cpp'),
        dependencies : [sdbus_dep],
        install : false,
      )
      test(
        'file-chooser',
        py3,
        args : [files('run_file_chooser_test.py'), acl_exe, framework_android_jar, 'portal',
                file_chooser_stub],
        depends : [acl_exe, file_chooser_stub],
        timeout : 300,
      )
    endif
    # A portal that owns its bus name and never answers costs an app's start two seconds,
    # not two default D-Bus timeouts. Runs a private session bus with a stand-in on it.
    # Needs sdbus-c++ and dbus-daemon; SKIPs without the latter.
    if have_sdbus
      silent_name_stub = executable(
        'acl-silent-name-stub',
        files('silent_name_stub_main.cpp'),
        dependencies : [sdbus_dep],
        install : false,
      )
      test(
        'portal-timeout',
        py3,
        args : [files('run_portal_timeout_test.py'), appearance_probe, silent_name_stub],
        depends : [appearance_probe, silent_name_stub],
        timeout : 120,
      )
    endif
    # An exception no thread catches is logged as "FATAL EXCEPTION", thrown or handed to the
    # handler directly, and the app goes on; and ACL_EXIT_STACKS names a
    # thread that calls System.exit. Starts a headless Weston for itself. Needs host ART;
    # SKIPs otherwise, which includes CI.
    test(
      'uncaught-exception',
      py3,
      args : [files('run_uncaught_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
    )
    # A content provider whose android:authorities is a string resource is reached under the
    # string's value. The fixture is built with aapt2. Starts a headless Weston for itself.
    # Needs host ART; SKIPs otherwise, which includes CI.
    test(
      'provider-authority',
      py3,
      args : [files('run_provider_authority_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
    )
    # `a4l run --service --present` gives a media browser service a window: its tabs and
    # lists, a track played from its row and paused from the transport bar. Starts a headless
    # Weston for itself. Needs host ART; SKIPs otherwise, which includes CI.
    test(
      'media-browse',
      py3,
      args : [files('run_media_browse_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
    )
    # RenderEffect's runtime shader, shader, bitmap and blend factories: each made, and each
    # view showing its effect's color. Starts a headless Weston for itself. Needs host ART;
    # SKIPs otherwise, which includes CI.
    test(
      'render-effects',
      py3,
      args : [files('run_render_effects_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
    )
    # RenderScript's ScriptIntrinsicBlur on a4l's own natives (#162): ARGB_8888 and ALPHA_8
    # bitmaps, copied and shared allocations, and another intrinsic refused. Starts a
    # headless Weston for itself. Needs host ART; SKIPs otherwise, which includes CI.
    test(
      'renderscript-blur',
      py3,
      args : [files('run_renderscript_blur_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
    )
    # A JPEG encoded and decoded at full size, 1/2 and 1/4: the graphics library's libjpeg
    # calls must reach the AOSP libjpeg it was built for, not the host's that a4l loads too.
    # Starts a headless Weston for itself. Needs host ART; SKIPs otherwise, which includes CI.
    test(
      'jpeg-sampled',
      py3,
      args : [files('run_jpeg_sampled_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
    )
    # A view's ViewTreeObserver listeners (global layout, pre-draw, draw), for an Activity
    # started from another's onCreate whose view registers before it is in a window. Starts a
    # headless Weston for itself. Needs host ART; SKIPs otherwise, which includes CI.
    test(
      'tree-observer',
      py3,
      args : [files('run_tree_observer_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
    )
    # A WebView made after the app is up, in an app with no native code of its own: the page
    # loads, its script runs, and the Activity's Resources hold the WebView's. Starts a
    # headless Weston for itself. Needs host ART and a WebView APK (the AOSP prebuilt);
    # SKIPs otherwise, which includes CI.
    test(
      'webview-late',
      py3,
      args : [files('run_webview_late_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
    )
    # A sign-in through a browser tab: the app opens its sign-in page with a Custom Tabs
    # intent, a4l shows it in the app's window, and the page's redirect to the app's own
    # scheme starts the app's redirect Activity, which ends the tab. A second run closes a
    # tab with its button. Starts a headless Weston for itself. Needs what webview-late
    # needs; SKIPs otherwise, which includes CI. is_parallel off: the second run taps at set
    # times.
    test(
      'browser-tab',
      py3,
      args : [files('run_browser_tab_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 600,
      is_parallel : false,
    )
    # A page in a browser tab goes to an https address the app claims: to the app where the site
    # lists it, and not elsewhere. Starts a headless Weston and sites of its own.
    test(
      'app-link',
      py3,
      args : [files('run_app_link_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 400,
      is_parallel : false,
    )
    # Video on a TextureView: a fixture app decodes an H.264 clip onto
    # new Surface(surfaceTexture), and the test reads back the frame a4l rendered and checks the
    # picture inside the TextureView, with the frame imported on the GPU and with its pixels
    # copied. Starts a headless Weston for itself. Needs host ART, ffmpeg and a render node;
    # SKIPs otherwise, which includes CI.
    test(
      'texture-view-video',
      py3,
      args : [files('run_texture_view_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # A camera module that was built has to load: without this, the tests below would SKIP for a
    # machine without a camera.
    camera_test_env = {'ACL_TEST_CAMERA_MODULE' : have_libcamera ? '1' : '0'}
    # android.hardware.Camera's preview, from libcamera's simulated camera: on a TextureView with
    # the bytes to a PreviewCallback, turned, in the app's own GL,
    # and on a SurfaceView, and takePicture. Needs host ART, a libcamera
    # with the virtual pipeline and a render node; SKIPs otherwise, which includes CI.
    foreach mode : ['view', 'turned', 'gl', 'surface', 'photo', 'camera2']
      test(
        'camera-preview-' + mode,
        py3,
        args : [files('run_camera_preview_test.py'), acl_exe, framework_android_jar, mode],
        depends : [acl_exe, acl_camera_module],
        env : camera_test_env,
        timeout : 300,
        is_parallel : false,
      )
    endforeach
    # A closed camera whose last picture is still held lets libcamera go. Needs a libcamera with
    # the virtual pipeline and bubblewrap; SKIPs otherwise, which includes CI.
    test(
      'camera-hold',
      py3,
      args : [files('run_camera_hold_test.py'), acl_camera_probe],
      depends : [acl_camera_probe, acl_camera_module],
      env : camera_test_env,
      timeout : 90,
    )
    # The brightness an app's window asks for and a camera's preview raises, on a pretend
    # backlight. Needs what camera-preview needs; SKIPs otherwise.
    test(
      'brightness',
      py3,
      args : [files('run_brightness_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe, acl_camera_module],
      env : camera_test_env,
      timeout : 300,
      is_parallel : false,
    )
    # The same with a 1280x720 clip in the 640x360 TextureView: frames that are converted are
    # converted at the view's size.
    test(
      'texture-view-video-720p',
      py3,
      args : [files('run_texture_view_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      env : ['ACL_TEST_VIDEO_SIZE=1280x720'],
      timeout : 300,
      is_parallel : false,
    )
    # The same drawn with OpenGL ES, as on a device without a Vulkan driver.
    test(
      'texture-view-video-gles',
      py3,
      args : [files('run_texture_view_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      env : ['ACL_PRESENT_GLES=1'],
      timeout : 300,
      is_parallel : false,
    )
    # The same with an HEVC Main 10 clip, converted from the decoder's 10-bit frames.
    test(
      'texture-view-video-hevc10',
      py3,
      args : [files('run_texture_view_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      env : ['ACL_TEST_VIDEO_CODEC=hevc10'],
      timeout : 300,
      is_parallel : false,
    )
    # The same with the codec in another process (#571): the Surface goes to it over Binder,
    # through a process that only passes it on.
    test(
      'texture-view-video-remote',
      py3,
      args : [files('run_texture_view_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      env : ['ACL_TEST_VIDEO_REMOTE=1'],
      timeout : 300,
      is_parallel : false,
    )
    # Video across the --split boundary (ADR-0009 C3): a fixture app decodes an H.264 clip onto
    # a SurfaceView in the confined app process, and the test asserts the decoded frames reach
    # the broker's video plane with none refused. Starts a headless Weston for itself. Needs
    # host ART, ffmpeg, VA-API and bubblewrap; SKIPs otherwise, which includes CI.
    test(
      'split-video',
      py3,
      args : [files('run_split_video_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # Audio across the --split boundary (ADR-0009): a fixture app plays a tone through
    # SoundPool in the confined app process, and the test asserts every frame it sent reached
    # the broker's audio sink. The sink is the counting one: no sound, no audio daemon. Needs
    # host ART, ffmpeg and bubblewrap; SKIPs otherwise, which includes CI.
    test(
      'split-audio',
      py3,
      args : [files('run_split_audio_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # android.media.AudioTrack on host ART, single-process and under --split: a fixture app
    # plays two streaming tracks with blocking writes; the test asserts every frame reached
    # the sink, the playback position reached the end, and the writes took as long as the
    # audio. Counting sink: no sound. Needs host ART; SKIPs otherwise, which includes CI.
    test(
      'audio-track',
      py3,
      args : [files('run_audio_track_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # A GLSurfaceView laid out again while it renders, single-process and under --split: the
    # renderer must go on drawing and its surface must not be reported destroyed. Starts a
    # headless Weston for itself. Needs host ART; SKIPs otherwise, which includes CI.
    test(
      'gl-surface-relayout',
      py3,
      args : [files('run_gl_surface_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # An app that moves itself to the back (Activity.moveTaskToBack) and is asked for again
    # with `a4l open`, on the GL present and on the View-tree present: paused, stopped,
    # its window off the screen, nothing drawn; then restarted, resumed and drawing. Starts
    # a headless Weston and a broker for itself. Needs host ART; SKIPs otherwise, which
    # includes CI.
    test(
      'move-to-back',
      py3,
      args : [files('run_move_to_back_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # The same fixture started by the app broker, as an installed app is from its launcher
    # entry: its window must be the GL one too. Starts a headless Weston and a broker for
    # itself. Needs host ART; SKIPs otherwise, which includes CI.
    test(
      'gl-surface-broker',
      py3,
      args : [files('run_gl_surface_test.py'), acl_exe, framework_android_jar, 'broker'],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # The same fixture with its window resized by the compositor, single-process and under
    # --split. Starts a headless sway for itself. Needs host ART and sway; SKIPs otherwise,
    # which includes CI. Its own test so that a machine without sway shows a skip.
    test(
      'gl-surface-resize',
      py3,
      args : [files('run_gl_surface_test.py'), acl_exe, framework_android_jar, 'resize'],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # A View-tree app whose window the compositor resizes, single-process and under --split:
    # a4l takes the size up and tells the app with a configuration change. Starts a headless
    # sway for itself. Needs host ART and sway; SKIPs otherwise, which includes CI.
    test(
      'view-window-resize',
      py3,
      args : [files('run_view_resize_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # An app that asks for landscape on an upright screen: the picture is presented turned
    # and the app is told the landscape size; a floating window is left alone. Starts a
    # headless sway for itself. Needs host ART and sway; SKIPs otherwise, which includes CI.
    test(
      'window-rotation',
      py3,
      args : [files('run_rotation_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # An app that hides the system bars: its window is made fullscreen where it may be, and
    # given back when the app shows them. Starts a headless sway for itself. Needs host ART
    # and sway; SKIPs otherwise, which includes CI.
    test(
      'window-fullscreen',
      py3,
      args : [files('run_fullscreen_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # An app that asks for the screen to stay on, by window flag and by view, in its window
    # and in a dialog: the compositor is told, and told again when it stops. Starts a headless
    # sway for itself. Needs host ART and sway; SKIPs otherwise, which includes CI.
    test(
      'keep-screen-on',
      py3,
      args : [files('run_keep_screen_on_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # A window an app draws with its own EGL surface, made fullscreen after it has shown
    # frames: the compositor is told the surface's new size. Starts a headless sway for
    # itself. Needs host ART and sway; SKIPs otherwise, which includes CI.
    test(
      'gl-window-resize',
      py3,
      args : [files('run_gl_window_resize_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # The same, drawn with OpenGL ES: what a GPU without a Vulkan driver gets.
    test(
      'view-window-resize-gles',
      py3,
      args : [files('run_view_resize_test.py'), acl_exe, framework_android_jar],
      env : {'ACL_PRESENT_GLES': '1'},
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # A ViewPager2 page given its content when it is selected, as Spotify's video feed does:
    # the RecyclerView asks for a layout during its own first one, and a4l must not lose it.
    # Built against the AOSP tree's androidx prebuilts. Needs host ART; SKIPs otherwise, which
    # includes CI.
    test(
      'view-pager2',
      py3,
      args : [files('run_view_pager2_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # The same app on a scaled output (sway at 1.5 and 2): a4l reads the true scale, tells
    # the app its density, keeps its view 1280 pixels wide when the window is sized in the
    # compositor's units, and puts one of the app's pixels on each of the screen's. Needs
    # host ART and sway; SKIPs otherwise, which includes CI.
    test(
      'hidpi-app',
      py3,
      args : [files('run_hidpi_app_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # With no Vulkan driver a4l says it cannot draw and stops; it does not run on unseen. Needs
    # host ART; SKIPs otherwise, which includes CI.
    test(
      'no-vulkan-app',
      py3,
      args : [files('run_no_vulkan_app_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
    )
    # Nine-patches drawn as Android draws them: one an app builds itself, as WhatsApp builds
    # its chat bubbles (a chunk with its offsets left 0), filtered where it stretches, on a
    # canvas of another density, a chunk too short to be one, and a .9.png decoded with its
    # chunk, padding and insets through ImageDecoder and BitmapFactory, as is and scaled for
    # density. Needs host ART; SKIPs otherwise, which includes CI.
    test(
      'nine-patch',
      py3,
      args : [files('run_nine_patch_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # Paint's flags given back as set, and a scaled bitmap filtered as FILTER_BITMAP_FLAG asks
    # (Java's default paint has it): drawBitmap to a rect and through a Matrix, and a
    # BitmapShader. Text's outline (getTextPath), and text drawn by the paint's alignment. Needs host ART; SKIPs otherwise, which includes CI.
    test(
      'paint-flags',
      py3,
      args : [files('run_paint_flags_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # NDK calls Google Maps and YouTube link, from an app's own library: AImageDecoder on a
    # thread Java does not know, AndroidBitmap_lockPixels of each kind of Bitmap, and
    # AChoreographer's refresh rate callbacks. Needs host ART and
    # a built bionic; SKIPs otherwise, which includes CI.
    test(
      'ndk-calls',
      py3,
      args : [files('run_ndk_calls_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # An app's native code and Java pass Binder objects to each other and call them
    # (libbinder_ndk, #570). Needs host ART and a built bionic; SKIPs otherwise, which includes CI.
    test(
      'ndk-binder',
      py3,
      args : [files('run_ndk_binder_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # a4l's test fling (ACL_TEST_FLING), which the scroll benchmarks drive an app with: each
    # fling reaches the view once, a Down, four Moves and an Up, while a4l presents nothing new.
    # Needs host ART; SKIPs otherwise, which includes CI.
    test(
      'test-fling',
      py3,
      args : [files('run_test_fling_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # Bitmap.createBitmap(Picture), which draws a RenderNode into a Bitmap. Needs host ART; SKIPs
    # otherwise, which includes CI.
    test(
      'picture-bitmap',
      py3,
      args : [files('run_picture_bitmap_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # What follows a finger goes in even steps: a real touch of a headless Mutter's, reported at a
    # rate that is not the screen's. Needs host ART, Mutter and python-dbus; SKIPs otherwise,
    # which includes CI.
    test(
      'touch-scroll',
      py3,
      args : [files('run_touch_scroll_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # Gestures of two fingers: a pinch over an Activity and over a Dialog, and a finger on each
    # of two views. Needs host ART; SKIPs otherwise, which includes CI.
    test(
      'two-fingers',
      py3,
      args : [files('run_two_fingers_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # The idle gate on the default present path: a still screen is drawn once, not at every
    # frame, and a change after it still shows. Needs host ART; SKIPs otherwise, which
    # includes CI.
    test(
      'idle-gate',
      py3,
      args : [files('run_idle_gate_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # android.graphics.Interpolator: keyframes, repeats, blends, and the FREEZE_END that ends
    # a scrollbar fade, without which a still list is drawn at every frame. Needs host ART;
    # SKIPs otherwise, which includes CI.
    test(
      'interpolator',
      py3,
      args : [files('run_interpolator_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # StatFs("/data") on a machine with no /data, as SQLiteGlobal asks for its page size.
    # Needs host ART; SKIPs otherwise, which includes CI.
    test(
      'statfs-data',
      py3,
      args : [files('run_statfs_data_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # android.net.LocalSocket: data, names, descriptors and the peer (#683).
    # Needs host ART; SKIPs otherwise, which includes CI.
    test(
      'local-socket',
      py3,
      args : [files('run_local_socket_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # Inflater.inflate writes only the bytes it returns, with the chunk inflate behind it.
    # Needs host ART; SKIPs otherwise, which includes CI.
    test(
      'inflate-bounds',
      py3,
      args : [files('run_inflate_bounds_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # An app's SharedPreferences (where they are kept, one store per file, delete) and the
    # browser a4l reports for a web link. Needs host ART; SKIPs otherwise, which includes CI.
    test(
      'app-prefs',
      py3,
      args : [files('run_app_prefs_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # Binder between two a4l processes over a socket pair (#155): the fixture as a server and
    # as a client. Needs host ART; SKIPs otherwise, which includes CI.
    test(
      'binder-link',
      py3,
      args : [files('run_binder_link_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # The same, the two being separate packages joined by the app broker (`a4l broker`):
    # each gets a uid from it, and the client's lookup makes the link.
    test(
      'binder-broker',
      py3,
      args : [files('run_binder_link_test.py'), acl_exe, framework_android_jar, '--broker']
             + (have_sdbus ? [permission_stub] : []),
      depends : have_sdbus ? [acl_exe, permission_stub] : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # AccountManager between apps: accounts added through another app's authenticator, which the
    # app broker starts, and what an app signed with another key may see of them. The fixture is
    # built with aapt2. Needs host ART; SKIPs otherwise, which includes CI.
    test(
      'shared-accounts',
      py3,
      args : [files('run_shared_accounts_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 600,
      is_parallel : false,
    )
    # An app's sync adapter: run when the app asks, one at a time, cancelled, and its settings kept
    # between runs. The fixture is built with aapt2. Needs host ART; SKIPs otherwise, which
    # includes CI.
    test(
      'account-sync',
      py3,
      args : [files('run_account_sync_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 360,
      is_parallel : false,
    )
    # The question whether an app may see them, with a stand-in store and dialog.
    if have_sdbus
      test(
        'shared-accounts-ask',
        py3,
        args : [files('run_shared_accounts_test.py'), acl_exe, framework_android_jar,
                permission_stub],
        depends : [acl_exe, permission_stub],
        timeout : 600,
        is_parallel : false,
      )
    endif
    # The Gservices provider a4l has in Play services' process: written by an app of that
    # package, read over the app broker by an app that asks for the permission and by no other.
    # The fixture is built with aapt2. Needs host ART; SKIPs otherwise, which includes CI.
    test(
      'gservices',
      py3,
      args : [files('run_gservices_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # tools/run-apk.sh on an APKPure .xapk, whose base is named after the package and whose
    # splits manifest.json lists. Needs host ART; SKIPs otherwise, which includes CI.
    test(
      'xapk-bundle',
      py3,
      args : [files('run_xapk_bundle_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # getCurrentLocation's timeout and cancel, and GNSS status with satellites, as an app sees
    # them, against a stand-in gpsd that is slow to give a fix. Needs host ART; SKIPs otherwise,
    # which includes CI.
    if have_location
      test(
        'location-app',
        py3,
        args : [files('run_location_app_test.py'), acl_exe, framework_android_jar],
        depends : [acl_exe],
        timeout : 300,
        is_parallel : false,
      )
    endif
    # Proximity alerts (requestGeofence) against a replayed track: enter, exit, and nothing for
    # an expired or a removed alert. Needs host ART; SKIPs otherwise, which includes CI.
    if have_location
      test(
        'location-geofence',
        py3,
        args : [files('run_location_geofence_test.py'), acl_exe, framework_android_jar],
        depends : [acl_exe],
        timeout : 300,
        is_parallel : false,
      )
    endif
    # NMEA (addNmeaListener) from a replayed capture: the good sentences in order, stamped
    # now, and not an AIS line or a bad one. Needs host ART; SKIPs otherwise, which includes CI.
    if have_location
      test(
        'location-nmea',
        py3,
        args : [files('run_location_nmea_test.py'), acl_exe, framework_android_jar],
        depends : [acl_exe],
        timeout : 300,
        is_parallel : false,
      )
    endif
    # The apps for checks on a device build, and the GPS walk app counts what a recorded
    # receiver gives. Needs host ART; SKIPs otherwise, which includes CI.
    if have_location and have_modem
      test(
        'device-apps',
        py3,
        args : [files('run_device_apps_test.py'), acl_exe, framework_android_jar],
        depends : [acl_exe],
        timeout : 300,
        is_parallel : false,
      )
    endif
    # The Bluetooth LE and GATT classes, used as an app uses them with no device in reach.
    # Needs host ART; SKIPs otherwise, which includes CI.
    test(
      'bluetooth-le',
      py3,
      args : [files('run_bluetooth_le_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # LE scan and the GATT client over BlueZ, against a stand-in for the daemon on a private
    # bus. Needs host ART, dbus-daemon and Python's dbus and gi modules; SKIPs otherwise.
    test(
      'bluetooth-gatt',
      py3,
      args : [files('run_bluetooth_gatt_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # An app's request to turn Bluetooth on: asked with the desktop's dialog, against a
    # stand-in for the daemon. Needs what bluetooth-gatt needs; SKIPs otherwise.
    if have_sdbus
      test(
        'bluetooth-enable',
        py3,
        args : [files('run_bluetooth_enable_test.py'), acl_exe, framework_android_jar,
                permission_stub],
        depends : [acl_exe, permission_stub],
        timeout : 300,
        is_parallel : false,
      )
    endif
    # Advertising and a GATT server over BlueZ, against the same stand-in, which then plays
    # a phone that connects. Needs what bluetooth-gatt needs; SKIPs otherwise.
    test(
      'bluetooth-peripheral',
      py3,
      args : [files('run_bluetooth_peripheral_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # An app in the background is not woken by Bluetooth signals it has no use for, nor by
    # a4l's own idle check. Needs host ART, dbus-daemon and Python's dbus and gi modules;
    # SKIPs otherwise.
    test(
      'background-wakeups',
      py3,
      args : [files('run_background_wakeups_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 240,
      is_parallel : false,
    )
    # A background app ends with a job due days later, stays for one due soon, and passes over
    # a broker message it does not know. Needs host ART; SKIPs otherwise.
    test(
      'job-idle',
      py3,
      args : [files('run_job_idle_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 240,
      is_parallel : false,
    )
    # Two background apps with a link between them end once it is not used; a bound Service, one
    # in the foreground and ACL_BACKGROUND_KEEP keep one. Needs host ART; SKIPs otherwise.
    test(
      'link-idle',
      py3,
      args : [files('run_link_idle_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 240,
      is_parallel : false,
    )
    # ACL_SLOW_MAIN: a main-thread message that runs long is logged by what it is, one that
    # does not is not. Needs host ART; SKIPs otherwise, which includes CI.
    test(
      'slow-main',
      py3,
      args : [files('run_slow_main_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 300,
      is_parallel : false,
    )
    # An app's code compiled ahead of time with its APK's baseline profile: `a4l profile`
    # writes what ART's profman reads, ACL_AOT=1 compiles at the first start and ART runs that
    # code, the second start finds it current, ACL_AOT=remove deletes it. Needs host ART;
    # SKIPs otherwise, which includes CI.
    test(
      'app-aot',
      py3,
      args : [files('run_app_aot_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 600,
    )
    # tools/compile-app.sh: an app compiled here for a machine that runs a4l from a staged
    # runtime. Without an AOSP tree it checks the refusals, which is what CI runs; with one it
    # stages a runtime, compiles the fixture for it at other paths, moves both there and runs
    # the app from that code. It writes a few hundred MB in the build directory.
    test(
      'compile-app',
      py3,
      args : [files('run_compile_app_test.py'), acl_exe, meson.project_source_root(),
              framework_android_jar],
      depends : [acl_exe],
      timeout : 900,
      is_parallel : false,
    )
    # A host jar build that fails (framework/acl_host does not compile) stops run-apk.sh with
    # the compiler's error and leaves the jars as they were, instead of starting the app with
    # none. Runs a copy of the script on a copy of the sources. Needs host ART; SKIPs
    # otherwise, which includes CI.
    test(
      'run-apk-host-jars',
      py3,
      args : [files('run_host_jars_test.py'), acl_exe, meson.project_source_root()],
      depends : [acl_exe],
      timeout : 300,
    )
    # What ACL_FRAME_STATS reports, and the two savings it measures: an immutable bitmap's
    # draws share its pixels (only a mutable one's are copied, and it still shows its latest
    # pixels), and Skia's compiled GPU programs are kept on disk for the next run, which
    # survives a damaged cache or none. Needs host ART; SKIPs otherwise, which includes CI.
    test(
      'gpu-stats',
      py3,
      args : [files('run_gpu_stats_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 600,
      is_parallel : false,
    )
    # The same on OpenGL ES, whose programs are kept in the same way.
    test(
      'gpu-stats-gles',
      py3,
      args : [files('run_gpu_stats_test.py'), acl_exe, framework_android_jar],
      env : {'ACL_PRESENT_GLES': '1'},
      depends : [acl_exe],
      timeout : 600,
      is_parallel : false,
    )
    # An audio decoder in MediaCodec, end to end: a fixture app decodes AAC through MediaCodec
    # (dequeue calls and a Callback) into an AudioTrack, single-process and under --split.
    # Counting sink: no sound. Needs host ART and FFmpeg; SKIPs otherwise, which includes CI.
    test(
      'audio-codec',
      py3,
      args : [files('run_audio_codec_test.py'), acl_exe, framework_android_jar],
      depends : [acl_exe],
      timeout : 400,
      is_parallel : false,
    )
  endif
endif

# a4l refresh: what an update leaves to do for the installed apps (src/broker/refresh.h), with a
# script for the compiler, and the charger's message sent in a network namespace.
if py3.found()
  test(
    'refresh',
    py3,
    args : [files('run_refresh_test.py'), acl_exe],
    depends : [acl_exe],
    timeout : 120,
  )
endif

# media::AudioDecoder on each codec a4l names a decoder for (AAC, MP3, Opus, Vorbis, FLAC): a
# tone encoded by the ffmpeg CLI is cut into access units as an Android player would receive
# them, decoded, and measured. Needs the ffmpeg CLI and libraries; a codec either lacks is
# skipped and named.
if py3.found() and have_ffmpeg
  test(
    'audio-decode',
    py3,
    args : [files('run_audio_decode_test.py'), audio_decode_probe],
    depends : [audio_decode_probe],
    timeout : 120,
  )
endif

if py3.found() and have_jni
  hello_apk = custom_target(
    'hello-apk',
    input : files('../fixtures/make_hello_apk.py'),
    output : 'hello.apk',
    command : [py3, '@INPUT@', '@OUTPUT@'],
    depend_files : files('../fixtures/make_axml.py'),
  )
  test(
    'run-apk',
    py3,
    args : [files('run_apk_test.py'), acl_exe, hello_apk],
    depends : [acl_exe, hello_apk],
    timeout : 120,
  )

  # Gate G2.a: the framework boot-classpath seam. probe.apk's main() calls a class
  # (com.acl.fw.Probe) that is NOT bundled; it must come from --framework. Uses
  # the javac from the SAME java_home as the detected libjvm (class-file version).
  javac = find_program(java_home / 'bin' / 'javac', required : false)
  if javac.found()
    probe_apk = custom_target(
      'probe-apk',
      input : files('../fixtures/make_hello_apk.py'),
      output : 'probe.apk',
      command : [py3, '@INPUT@', '--probe', '@OUTPUT@'],
      depend_files : files('../fixtures/make_axml.py'),
    )
    framework_classes = custom_target(
      'framework-probe-classes',
      input : files('../fixtures/framework/com/acl/fw/Probe.java'),
      output : 'framework',
      command : [javac, '-d', '@OUTPUT@', '@INPUT@'],
    )
    test(
      'run-apk-framework',
      py3,
      args : [files('run_framework_test.py'), acl_exe, probe_apk,
              framework_classes],
      depends : [acl_exe, probe_apk, framework_classes],
      timeout : 120,
    )

    # Gate G2.b: the JNI native underside. log.apk's main() calls
    # android.util.Log.i(...); the framework Log shim's native write0() is bound by
    # a4l (RegisterNatives) and forwards to acl::log.
    log_apk = custom_target(
      'log-apk',
      input : files('../fixtures/make_hello_apk.py'),
      output : 'log.apk',
      command : [py3, '@INPUT@', '--log', '@OUTPUT@'],
      depend_files : files('../fixtures/make_axml.py'),
    )
    # The framework boot classpath (android.* shims + vendored AOSP), built once by
    # framework/meson.build and shared here — the same artifact `a4l run` uses by
    # default. (framework_classes is a real target under have_jni, which this block
    # requires.)
    framework_shim = framework_boot_classes
    test(
      'run-apk-log',
      py3,
      args : [files('run_log_test.py'), acl_exe, log_apk, framework_shim],
      depends : [acl_exe, log_apk, framework_shim],
      timeout : 120,
    )

    # Gate G2.d: the Android Activity entry point. activity.apk's launcher is
    # MainActivity extends android.app.Activity; `a4l run` instantiates it and
    # drives onCreate/onStart/onResume against the shimmed framework — no main().
    activity_apk = custom_target(
      'activity-apk',
      input : files('../fixtures/make_activity_apk.py'),
      output : 'activity.apk',
      command : [py3, '@INPUT@', '@OUTPUT@'],
      depend_files : files('../fixtures/make_axml.py'),
    )
    test(
      'run-apk-activity',
      py3,
      args : [files('run_activity_test.py'), acl_exe, activity_apk, framework_shim],
      depends : [acl_exe, activity_apk, framework_shim],
      timeout : 120,
    )

    # The same Activity, but on REAL host ART (--vm=art): the harness d8s the vendored
    # framework + a MainActivity fixture into an ART-loadable (zipaligned) APK and
    # asserts the lifecycle runs on host libart. Needs a host ART build (ACL_ART_HOME)
    # + the AOSP host toolchain (d8/zipalign/jdk) — it SKIPs (exit 77) when absent, so
    # CI stays green without ART. Reuses activity.apk's binary manifest + android.jar.
    if framework_android_jar != ''
      test(
        'run-apk-activity-art',
        py3,
        args : [files('run_activity_art_test.py'), acl_exe,
                meson.project_source_root(), framework_android_jar, activity_apk],
        depends : [acl_exe, activity_apk],
        timeout : 300,
      )
    endif

    # ADR-5 / R-6: an app's BIONIC-ABI lib/<abi>/*.so, loaded in-process by a4l's bionic
    # loader on the real ART path — System.loadLibrary from an Activity, routed through the
    # gated Runtime.nativeLoad hook, JNI_OnLoad + a full down/up-call round trip (=4250).
    # Needs a host ART build (ACL_ART_HOME) + the AOSP host toolchain + a built bionic
    # ($AOSP, for the linker/sysroot/stub); SKIPs (exit 77) when absent. See docs/ndk-scope.md.
    if framework_android_jar != ''
      ndk_apk = custom_target(
        'ndk-apk',
        input : files('../fixtures/make_ndk_apk.py'),
        output : 'ndk.apk',
        command : [py3, '@INPUT@', '@OUTPUT@'],
        depend_files : files('../fixtures/make_axml.py'),
      )
      test(
        'run-apk-ndk-art',
        py3,
        args : [files('run_ndk_art_test.py'), acl_exe,
                meson.project_source_root(), framework_android_jar, ndk_apk],
        depends : [acl_exe, ndk_apk],
        timeout : 300,
      )
      # The same library in an app bundle's ABI split, not in the APK a4l runs: base.apk has
      # no lib/, and a4l reads the libraries from split_config.x86_64.apk in ACL_SPLIT_APKS.
      test(
        'run-apk-ndk-art-split',
        py3,
        args : [files('run_ndk_art_test.py'), acl_exe,
                meson.project_source_root(), framework_android_jar, ndk_apk, '--split'],
        depends : [acl_exe, ndk_apk],
        timeout : 300,
      )
      # The same libraries loaded by path from inside the APK, stored and page-aligned there.
      test(
        'run-apk-ndk-art-in-apk',
        py3,
        args : [files('run_ndk_art_test.py'), acl_exe,
                meson.project_source_root(), framework_android_jar, ndk_apk, '--in-apk'],
        depends : [acl_exe, ndk_apk],
        timeout : 300,
      )
      # The multi-thread boundary: only the thread that bootstrapped the bionic linker has a
      # bionic TCB, so a native called off the main thread must be refused BY NAME rather than
      # run on another thread's TCB and return with its glibc %fs (which detaches the caller from
      # its own TLS — ART then dies later in the GC). Same fixture, ACL_NDK_TEST_WORKER=1.
      test(
        'run-apk-ndk-art-worker',
        py3,
        args : [files('run_ndk_art_test.py'), acl_exe,
                meson.project_source_root(), framework_android_jar, ndk_apk, '--worker'],
        depends : [acl_exe, ndk_apk],
        timeout : 300,
      )
      # A native thread attaches to the VM after another has detached, is given the donor the
      # first one had, and takes a native call from Java: it must run on its own bionic TCB,
      # not the one the first thread left cached in the donor. Same fixture,
      # ACL_NDK_TEST_DONOR=1.
      test(
        'run-apk-ndk-art-donor',
        py3,
        args : [files('run_ndk_art_test.py'), acl_exe,
                meson.project_source_root(), framework_android_jar, ndk_apk, '--donor'],
        depends : [acl_exe, ndk_apk],
        timeout : 300,
      )
      # The app's clock in a zone a4l is given (TZ=Asia/Tokyo): native code's localtime is
      # Tokyo's, where it read UTC. Same fixture, ACL_NDK_TEST_TZ=1; needs bwrap (SKIPs).
      test(
        'run-apk-ndk-art-tz',
        py3,
        args : [files('run_ndk_art_test.py'), acl_exe,
                meson.project_source_root(), framework_android_jar, ndk_apk, '--tz'],
        depends : [acl_exe, ndk_apk],
        timeout : 300,
      )
      # One native thread attaches to the VM, calls into Java and detaches, 400 times, as a
      # library's own thread does that attaches for each call it makes. ART leaves a page of
      # the thread's stack protected after each detach, so the thread must be shown the same
      # stack every time: shown one that began above that page, it lost a page an attach and
      # was refused as too small after about 250. Same fixture, ACL_NDK_TEST_CYCLES=1.
      test(
        'run-apk-ndk-art-cycles',
        py3,
        args : [files('run_ndk_art_test.py'), acl_exe,
                meson.project_source_root(), framework_android_jar, ndk_apk, '--cycles'],
        depends : [acl_exe, ndk_apk],
        timeout : 300,
      )
      # Eight native threads call RegisterNatives at once, as libraries loaded together do,
      # and a4l's record of the registrations survives it. Then the library is loaded 200
      # times while a thread watches JNI's function tables, which must not change. Same
      # fixture, ACL_NDK_TEST_STORM=1.
      test(
        'run-apk-ndk-art-storm',
        py3,
        args : [files('run_ndk_art_test.py'), acl_exe,
                meson.project_source_root(), framework_android_jar, ndk_apk, '--storm'],
        depends : [acl_exe, ndk_apk],
        timeout : 300,
      )
      # An app library installs a SIGSEGV handler of its own, as a crash reporter's native
      # part does, and a4l's is back in place 300 ms later. Same fixture,
      # ACL_NDK_TEST_HANDLER=1.
      test(
        'run-apk-ndk-art-handler',
        py3,
        args : [files('run_ndk_art_test.py'), acl_exe,
                meson.project_source_root(), framework_android_jar, ndk_apk, '--handler'],
        depends : [acl_exe, ndk_apk],
        timeout : 300,
      )
      # With an app library loaded, a4l's handler is over ART's fault handler: a null
      # dereference in Java must still be a NullPointerException, on the main thread, on a
      # thread that has called a native and on one that has not. Same fixture,
      # ACL_NDK_TEST_NULLCHECK=1.
      test(
        'run-apk-ndk-art-nullcheck',
        py3,
        args : [files('run_ndk_art_test.py'), acl_exe,
                meson.project_source_root(), framework_android_jar, ndk_apk, '--nullcheck'],
        depends : [acl_exe, ndk_apk],
        timeout : 300,
      )
      # ACL_JVMTI_TRACE logs a traced method's entry with its arguments, for a static
      # method and an instance one. Same fixture, ACL_NDK_TEST_TRACE=1. SKIPs without
      # ART's JVMTI plugin.
      test(
        'run-apk-ndk-art-trace',
        py3,
        args : [files('run_ndk_art_test.py'), acl_exe,
                meson.project_source_root(), framework_android_jar, ndk_apk, '--trace'],
        depends : [acl_exe, ndk_apk],
        timeout : 300,
      )
      # An app library plays through libaaudio.so: an output stream with a data callback,
      # into the null sink. Same fixture, ACL_NDK_TEST_AAUDIO=1.
      test(
        'run-apk-ndk-art-aaudio',
        py3,
        args : [files('run_ndk_art_test.py'), acl_exe,
                meson.project_source_root(), framework_android_jar, ndk_apk, '--aaudio'],
        depends : [acl_exe, ndk_apk],
        timeout : 300,
      )
      # An app library records and plays through libOpenSLES.so: an engine, a recorder whose
      # buffer queue is filled at the pace of the clock, and a player whose queue is emptied at
      # it, into the null sink. Same fixture, ACL_NDK_TEST_OPENSLES=1.
      test(
        'run-apk-ndk-art-opensles',
        py3,
        args : [files('run_ndk_art_test.py'), acl_exe,
                meson.project_source_root(), framework_android_jar, ndk_apk, '--opensles'],
        depends : [acl_exe, ndk_apk],
        timeout : 300,
      )
      # ANativeWindow producer end-to-end ([[flutter-texture-bridge]] M3c): a bionic-ABI .so drives
      # one frame through the real NDK ANativeWindow C ABI (fromSurface -> lock -> unlockAndPost)
      # into an a4l android.media.ImageReader, and the consumer acquires it. Runs the app through
      # run-apk.sh (the REAL vendored framework is needed for ImageReader), so it SKIPs when that or
      # the bionic toolchain is absent. The producer path a MediaCodec setVideoSurface would use.
      test(
        'run-apk-anw-producer-art',
        py3,
        args : [files('run_anw_producer_test.py'), acl_exe,
                meson.project_source_root(), framework_android_jar],
        depends : [acl_exe],
        timeout : 300,
      )
    endif

    # P2.2 / ADR-0008: a4l registers the REAL framework native floor from the host
    # libandroid_runtime (--vm=art + ACL_ART_NATIVE) and a framework native executes.
    # Needs a host ART build + the real framework DEX (m framework-minus-apex); SKIPs
    # (exit 77) when absent, so CI stays green without them.
    test(
      'run-apk-native-floor-art',
      py3,
      args : [files('run_native_floor_art_test.py'), acl_exe, meson.project_source_root()],
      depends : [acl_exe],
      timeout : 300,
    )

    # An app's directory is /, wherever a4l is started: user.dir and what File makes of
    # relative names. Needs a host ART build; SKIPs otherwise, which includes CI.
    test(
      'user-dir',
      py3,
      args : [files('run_user_dir_test.py'), acl_exe, meson.project_source_root()],
      depends : [acl_exe],
      timeout : 90,
    )

    # ADR-0002: the same app with NO --framework must load android.* off the staged
    # default boot classpath baked into the binary (build/framework/classes).
    test(
      'run-apk-default-framework',
      py3,
      args : [files('run_default_framework_test.py'), acl_exe, activity_apk,
              meson.project_build_root() / 'framework' / 'classes'],
      depends : [acl_exe, activity_apk, framework_shim],
      timeout : 120,
    )

    # ADR-0002 android.jar layer: an app references android.util.SparseArray (NOT a
    # shim); it must resolve from the staged android.jar stub layer. Only when
    # android.jar was found + staged (framework_android_jar); skipped otherwise.
    if framework_android_jar != ''
      stub_apk = custom_target(
        'stub-apk',
        input : files('../fixtures/make_hello_apk.py'),
        output : 'stub.apk',
        command : [py3, '@INPUT@', '--stub', '@OUTPUT@'],
        depend_files : files('../fixtures/make_axml.py'),
      )
      test(
        'run-apk-android-jar',
        py3,
        args : [files('run_android_jar_test.py'), acl_exe, stub_apk],
        depends : [acl_exe, stub_apk],
        timeout : 120,
      )
    endif

    # Gate G2.e (automotive media path): host a MediaBrowserService (no Views).
    # media.apk's MusicService extends android.service.media.MediaBrowserService;
    # `a4l run --service=...` drives onCreate + onGetRoot in-process (no Binder).
    media_apk = custom_target(
      'media-apk',
      input : files('../fixtures/make_media_apk.py'),
      output : 'media.apk',
      command : [py3, '@INPUT@', '@OUTPUT@'],
      depend_files : files('../fixtures/make_axml.py'),
    )
    test(
      'run-apk-media',
      py3,
      args : [files('run_media_test.py'), acl_exe, media_apk, framework_shim],
      depends : [acl_exe, media_apk, framework_shim],
      timeout : 120,
    )

    # Same media path, but the service extends the ANDROIDX MediaBrowserServiceCompat
    # (the base most real Auto media apps, e.g. Spotify, extend) — the host must
    # recognize it alongside the framework MediaBrowserService.
    media_compat_apk = custom_target(
      'media-compat-apk',
      input : files('../fixtures/make_media_compat_apk.py'),
      output : 'media_compat.apk',
      command : [py3, '@INPUT@', '@OUTPUT@'],
      depend_files : files('../fixtures/make_axml.py'),
    )
    test(
      'run-apk-media-compat',
      py3,
      args : [files('run_media_compat_test.py'), acl_exe, media_compat_apk, framework_shim],
      depends : [acl_exe, media_compat_apk, framework_shim],
      timeout : 120,
    )

    # Gate G1.5b (automotive CAL path): host a CarAppService (no Views). cal.apk's
    # CarApp -> Session -> Screen -> ListTemplate; `a4l run --cal=...` walks it and
    # the native CAL host (hosts/cal) renders + content-limits it. Automotive only.
    if profile_automotive
      cal_apk = custom_target(
        'cal-apk',
        input : files('../fixtures/make_cal_apk.py'),
        output : 'cal.apk',
        command : [py3, '@INPUT@', '@OUTPUT@'],
        depend_files : files('../fixtures/make_axml.py'),
      )
      test(
        'run-apk-cal',
        py3,
        args : [files('run_cal_test.py'), acl_exe, cal_apk, framework_shim],
        depends : [acl_exe, cal_apk, framework_shim],
        timeout : 120,
      )
    endif

    # Gate G2.e (media audio): an app writes PCM via android.media.AudioTrack; the
    # a4l native underside forwards it to acl::audio (counting sink here;
    # ACL_AUDIO=pipewire actually plays it on the daemon).
    audio_apk = custom_target(
      'audio-apk',
      input : files('../fixtures/make_audio_apk.py'),
      output : 'audio.apk',
      command : [py3, '@INPUT@', '@OUTPUT@'],
      depend_files : files('../fixtures/make_axml.py'),
    )
    test(
      'run-apk-audio',
      py3,
      args : [files('run_audio_test.py'), acl_exe, audio_apk, framework_shim],
      depends : [acl_exe, audio_apk, framework_shim],
      timeout : 120,
    )

    # PipeWire backend: the same app with ACL_AUDIO=pipewire routes PCM to the
    # PipeWire sink — streaming to the daemon if one is reachable, else falling back
    # to the null sink within a bounded budget (never hangs). Only when built with
    # libpipewire (have_pipewire); the test itself adapts to daemon presence.
    if have_pipewire
      test(
        'run-apk-audio-pipewire',
        py3,
        args : [files('run_audio_pipewire_test.py'), acl_exe, audio_apk, framework_shim],
        depends : [acl_exe, audio_apk, framework_shim],
        timeout : 120,
      )
    endif
    # A stream with nothing to play is stopped, against a PipeWire of the test's own.
    if have_pipewire
      test(
        'audio-rest',
        py3,
        args : [files('run_audio_rest_test.py'), audio_rest_probe_exe],
        depends : [audio_rest_probe_exe],
        timeout : 60,
      )
    endif
    # The same app with its samples going to an ALSA PCM (alsa-lib's null one): asked for
    # with ACL_AUDIO=alsa, and as the fallback when ACL_AUDIO=pipewire finds no daemon.
    if have_alsa
      test(
        'run-apk-audio-alsa',
        py3,
        args : [files('run_audio_alsa_test.py'), acl_exe, audio_apk, framework_shim],
        depends : [acl_exe, audio_apk, framework_shim],
        timeout : 120,
      )
    endif

    # Phase 2 (gfx/Canvas): gfx.apk's main() builds a custom MyView extends
    # android.view.View; v.draw(c) -> onDraw(c) fills a Bitmap-backed Canvas blue and
    # draws a red rect. The Canvas/Bitmap natives raster into acl::gfx::Surface and
    # aclDescribe() dumps sample pixels — verifiable headlessly (no compositor).
    gfx_apk = custom_target(
      'gfx-apk',
      input : files('../fixtures/make_gfx_apk.py'),
      output : 'gfx.apk',
      command : [py3, '@INPUT@', '@OUTPUT@'],
      depend_files : files('../fixtures/make_axml.py'),
    )
    test(
      'run-apk-gfx',
      py3,
      args : [files('run_gfx_test.py'), acl_exe, gfx_apk, framework_shim],
      depends : [acl_exe, gfx_apk, framework_shim],
      timeout : 120,
    )

    # Phase 2 (View traversal): view.apk's launcher MainActivity.onCreate does
    # setContentView(new Panel(this)); Panel extends ViewGroup holding two Tiles
    # (custom Views). After the launch lifecycle the ViewRoot driver (jvm_vm
    # render_content_view) runs measure -> layout -> draw over the tree into a
    # display-sized Bitmap: the top half rasters blue, the bottom half red —
    # verifiable headlessly. Proves View(Context) + a real measure/layout/draw pass.
    view_apk = custom_target(
      'view-apk',
      input : files('../fixtures/make_view_apk.py'),
      output : 'view.apk',
      command : [py3, '@INPUT@', '@OUTPUT@'],
      depend_files : files('../fixtures/make_axml.py'),
    )
    test(
      'run-apk-view',
      py3,
      args : [files('run_view_test.py'), acl_exe, view_apk, framework_shim],
      depends : [acl_exe, view_apk, framework_shim],
      timeout : 120,
    )

    # Tier C (full vertical): the same app, but `--present` shows its rendered
    # content view in a real Wayland window. run_view_present_test.py launches a
    # headless Weston and asserts a4l reports the frame was shown. Only when the
    # real wcs presenter is built and Weston is available; SKIPs otherwise.
    weston_prog = find_program('weston', required : false)
    if have_wcs and weston_prog.found()
      test(
        'run-apk-view-present',
        py3,
        args : [files('run_view_present_test.py'), acl_exe, view_apk, framework_shim],
        depends : [acl_exe, view_apk, framework_shim],
        timeout : 120,
      )

      # Tier C (continuous, JVM-driven): anim.apk's AnimView implements
      # Choreographer.FrameCallback and re-posts itself each frame; `a4l run
      # --present-frames=N` runs the Choreographer loop so the app redraws a moving
      # band and N distinct frames are presented to a headless Weston.
      anim_apk = custom_target(
        'anim-apk',
        input : files('../fixtures/make_anim_apk.py'),
        output : 'anim.apk',
        command : [py3, '@INPUT@', '@OUTPUT@'],
        depend_files : files('../fixtures/make_axml.py'),
      )
      test(
        'run-apk-anim-present',
        py3,
        args : [files('run_anim_present_test.py'), acl_exe, anim_apk, framework_shim],
        depends : [acl_exe, anim_apk, framework_shim],
        timeout : 120,
      )
    endif

    # Tier C (input): touch.apk's TouchView.onTouchEvent logs + repaints. The wm/
    # test compositor (close_compositor, built under src/wm when wayland-server +
    # wayland-scanner are present) injects a pointer tap, which the ViewRoot driver
    # turns into a MotionEvent and dispatches into the view. Uses the compositor,
    # not Weston (headless Weston has no input to inject).
    if have_wcs and wayland_server_dep.found() and find_program('wayland-scanner', required : false).found()
      touch_apk = custom_target(
        'touch-apk',
        input : files('../fixtures/make_touch_apk.py'),
        output : 'touch.apk',
        command : [py3, '@INPUT@', '@OUTPUT@'],
        depend_files : files('../fixtures/make_axml.py'),
      )
      test(
        'run-apk-touch-present',
        py3,
        args : [files('run_touch_test.py'), acl_exe, touch_apk, framework_shim,
                close_compositor],
        depends : [acl_exe, touch_apk, framework_shim, close_compositor],
        timeout : 120,
      )

      # Tier C (keyboard): key.apk's KeyView.onKeyDown logs. The same test compositor
      # advertises a keyboard and injects a key press (KEY_A), which the ViewRoot
      # driver turns into a KeyEvent (evdev->Android keycode) and dispatches.
      key_apk = custom_target(
        'key-apk',
        input : files('../fixtures/make_key_apk.py'),
        output : 'key.apk',
        command : [py3, '@INPUT@', '@OUTPUT@'],
        depend_files : files('../fixtures/make_axml.py'),
      )
      test(
        'run-apk-key-present',
        py3,
        args : [files('run_key_test.py'), acl_exe, key_apk, framework_shim,
                close_compositor],
        depends : [acl_exe, key_apk, framework_shim, close_compositor],
        timeout : 120,
      )
      # Key repeat: the compositor holds KEY_A with a repeat rate; the presenter's
      # loop polls the wcs KeyboardHandler repeat timerfd, so onKeyDown fires >1x.
      test(
        'run-apk-key-repeat',
        py3,
        args : [files('run_key_repeat_test.py'), acl_exe, key_apk, framework_shim,
                close_compositor],
        depends : [acl_exe, key_apk, framework_shim, close_compositor],
        timeout : 120,
      )

      # Hit-testing: hit.apk's content view is a Panel (ViewGroup) with two stacked
      # Tiles. The compositor taps at (100,50) -> ViewGroup.dispatchTouchEvent must
      # route it to the top tile (which logs "top"), not the bottom one.
      hit_apk = custom_target(
        'hit-apk',
        input : files('../fixtures/make_hit_apk.py'),
        output : 'hit.apk',
        command : [py3, '@INPUT@', '@OUTPUT@'],
        depend_files : files('../fixtures/make_axml.py'),
      )
      test(
        'run-apk-hit-present',
        py3,
        args : [files('run_hit_test.py'), acl_exe, hit_apk, framework_shim,
                close_compositor],
        depends : [acl_exe, hit_apk, framework_shim, close_compositor],
        timeout : 120,
      )

      # IME: ime.apk's ImeView returns an InputConnection, so the presenter enables
      # text-input-v3; the compositor (acting as the IME) commits "hello", which the
      # driver routes to InputConnection.commitText.
      ime_apk = custom_target(
        'ime-apk',
        input : files('../fixtures/make_ime_apk.py'),
        output : 'ime.apk',
        command : [py3, '@INPUT@', '@OUTPUT@'],
        depend_files : files('../fixtures/make_axml.py'),
      )
      test(
        'run-apk-ime-present',
        py3,
        args : [files('run_ime_test.py'), acl_exe, ime_apk, framework_shim,
                close_compositor],
        depends : [acl_exe, ime_apk, framework_shim, close_compositor],
        timeout : 120,
      )

      # Display metrics: the compositor advertises a wl_output whose mode is 1280x720;
      # a4l must query it before onCreate and seed android.view.Display, so the
      # app's getWindowManager()/getDefaultDisplay() reports 1280x720 (not the 1080p
      # default). Reuses touch.apk (any Activity queries the display on launch).
      test(
        'run-apk-display',
        py3,
        args : [files('run_display_test.py'), acl_exe, touch_apk, framework_shim,
                close_compositor],
        depends : [acl_exe, touch_apk, framework_shim, close_compositor],
        timeout : 120,
      )
      # The same output turned 90 degrees: the display is 720x1280.
      test(
        'run-apk-display-rotated',
        py3,
        args : [files('run_display_test.py'), acl_exe, touch_apk, framework_shim,
                close_compositor, 'rotated'],
        depends : [acl_exe, touch_apk, framework_shim, close_compositor],
        timeout : 120,
      )
    endif
  else
    message('javac not found; skipping run-apk-framework integration test.')
  endif
else
  message('python3/JDK not both available; skipping run-apk integration test.')
endif

# The keystore backend against a real gnome-keyring on a private session bus: in memory when
# the daemon has no default keyring, the Secret Service once it has a login keyring. Needs
# libsecret in the build and gnome-keyring-daemon at run time; SKIPs without the daemon.
if have_secret and have_jni
  test(
    'keystore-keyring',
    py3,
    args : [files('run_keystore_keyring_test.py'), keystore_probe],
    depends : [keystore_probe],
    timeout : 120,
  )
  # A locked keyring on a board with nobody at its screen (a stand-in Secret Service on a
  # private bus): with ACL_KEYRING_PROMPT=0 the probe does not ask and keeps keys in memory.
  # Needs dbus-daemon and PyGObject; SKIPs without them.
  test(
    'keystore-prompt-off',
    py3,
    args : [files('run_keystore_prompt_test.py'), keystore_probe],
    depends : [keystore_probe],
    timeout : 120,
  )
endif

# The gpsd location source against a stand-in gpsd (a TCP server in the test): the ?WATCH
# handshake, a report split across packets, a dropped connection and the reconnection, and
# no daemon at all. Needs nothing but the probe.
if have_location
  test(
    'location-gpsd',
    py3,
    args : [files('run_location_gpsd_test.py'), location_probe],
    depends : [location_probe],
    timeout : 120,
  )
endif

# The replay location source (a gpsd capture played back fast, at its pace, looping, and with
# untimed reports) and the auto source with a stand-in gpsd. Needs nothing but the probe.
if have_location
  test(
    'location-replay',
    py3,
    args : [files('run_location_replay_test.py'), location_probe],
    depends : [location_probe],
    timeout : 120,
  )
endif

# tools/gps-track.py: FIT, TCX and GPX tracks (made in the test) and made-up ones as gpsd
# captures, and one replayed through the probe. Needs nothing but Python and the probe.
if have_location
  test(
    'gps-track',
    py3,
    args : [files('run_gps_track_test.py'), files('../../tools/gps-track.py'), location_probe],
    depends : [location_probe],
    timeout : 120,
  )
endif

# Values, callbacks and exceptions across a4l and libsdbus-c++, over a private bus; and when
# sdbus-c++ is built from subprojects/sdbus-c++.wrap, that the library needs no libsystemd
# newer than it was built for.
if have_sdbus
  sdbus_boundary = executable('sdbus-boundary-test',
    files('sdbus_boundary_main.cpp'),
    dependencies : [sdbus_dep],
    build_by_default : false)
  sdbus_boundary_args = [files('run_sdbus_boundary_test.py'), sdbus_boundary]
  if sdbus_found_dep.type_name() == 'internal'
    sdbus_boundary_args += [subproject('sdbus-c++').get_variable('lib'),
                            sdbus_found_dep.get_variable(internal : 'libsystemd_api')]
  endif
  test(
    'sdbus-boundary',
    py3,
    args : sdbus_boundary_args,
    depends : [sdbus_boundary],
    timeout : 120,
  )
endif

# A backend finds a service the bus has not started: a private bus standing in for the system
# bus starts a stand-in UPower on demand, and acl-battery-probe must find and read it. Needs
# sdbus-c++ and dbus-daemon; SKIPs without the latter.
if have_sdbus
  upower_stub = executable(
    'acl-upower-stub',
    files('upower_stub_main.cpp'),
    dependencies : [sdbus_dep],
    install : false,
  )
  test(
    'bus-activation',
    py3,
    args : [files('run_bus_activation_test.py'), battery_probe, upower_stub],
    depends : [battery_probe, upower_stub],
    timeout : 120,
  )
endif

# A network daemon that owns its name and never answers must not hold up a4l: a stand-in
# systemd-networkd that does not reply, on a private bus standing in for the system bus.
# Needs sdbus-c++ and dbus-daemon; SKIPs without the latter.
if have_sdbus
  test(
    'net-timeout',
    py3,
    args : [files('run_net_timeout_test.py'), net_probe, networkd_stub],
    depends : [net_probe, networkd_stub],
    timeout : 120,
  )
endif

# The auto location source changing over to GeoClue2 after 5 s of gpsd's silence and back
# when gpsd has fixes again: a stand-in gpsd, and a stand-in GeoClue2 on a private bus standing
# in for the system bus. Needs sdbus-c++ and dbus-daemon; SKIPs without the latter.
if have_geoclue
  geoclue_stub = executable(
    'acl-geoclue-stub',
    files('geoclue_stub_main.cpp'),
    dependencies : [sdbus_dep],
    install : false,
  )
  test(
    'location-auto',
    py3,
    args : [files('run_location_auto_test.py'), location_probe, geoclue_stub],
    depends : [location_probe, geoclue_stub],
    timeout : 120,
  )
  # A GeoClue2 that never answers (as 2.7 does while it waits for a location agent): the
  # hub starts at once, and the setup gives up at the 5 s call timeout.
  test(
    'location-geoclue-timeout',
    py3,
    args : [files('run_location_geoclue_timeout_test.py'), location_probe, geoclue_stub],
    depends : [location_probe, geoclue_stub],
    timeout : 120,
  )
  # GeoClue2 as the source, with a receiver behind ModemManager: the satellites, the NMEA
  # sentences and an accuracy from the receiver's dilution of precision.
  if have_modem_gnss
    test(
      'location-geoclue-gnss',
      py3,
      args : [files('run_location_geoclue_gnss_test.py'), location_probe, geoclue_stub],
      depends : [location_probe, geoclue_stub],
      timeout : 120,
    )
  endif
  # Stopping the hub while GeoClue2 fixes arrive every 2 ms: no hang, no crash.
  test(
    'location-hub-stop',
    py3,
    args : [files('run_location_hub_stop_test.py'), location_probe, geoclue_stub],
    depends : [location_probe, geoclue_stub],
    timeout : 120,
  )
  # An app that stops listening for locations with GeoClue2 as the source, three times over.
  # Needs host ART as well; SKIPs otherwise, which includes CI.
  if framework_android_jar != ''
    test(
      'location-stop-app',
      py3,
      args : [files('run_location_stop_app_test.py'), acl_exe, framework_android_jar,
              geoclue_stub],
      depends : [acl_exe, geoclue_stub],
      timeout : 300,
      is_parallel : false,
    )
  endif
endif
