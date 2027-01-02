# SPDX-License-Identifier: Apache-2.0
# Provenance: original build configuration. No GPL-3.0 sources.
project(
  'a4l',
  'cpp',
  'c',   # only for scanner-generated protocol glue in the wm/ test compositor
  version : '0.1.0',
  license : 'Apache-2.0',
  meson_version : '>= 1.3.0',
  default_options : [
    # -O2 -g with the asserts in. Meson's own default is -O0.
    'buildtype=debugoptimized',
    'cpp_std=c++23',
    'warning_level=2',
    'werror=false',
    'default_library=static',
    'b_ndebug=if-release',
  ],
)

cxx = meson.get_compiler('cpp')

# --- Options ------------------------------------------------------------------
profile_automotive = get_option('profile_automotive')
build_tests        = get_option('tests')

# --- Optional OpenJDK (JVM) backend for runtime/ (ADR-0001 fallback) ----------
# Detect a JDK (JNI headers + libjvm). Meson's built-in `jni` dependency is
# unreliable across distros, so probe java.home directly. When no JDK is present
# the Jvm backend compiles out and create_vm(Jvm) reports Unavailable.
have_jni = false
jni_dep = declare_dependency()       # jni.h headers only (no libjvm link)
jvm_link_dep = declare_dependency()  # actual -ljvm link, for standalone JVM tools only
have_libjvm = false
java_home = ''
# -Djni_include=<dir>: take jni.h (and jni_md.h, in <dir> or <dir>/linux) from there and
# look for no JDK. That is all the ART backend needs of one, and what a build with no JDK
# on the build machine, or a cross build, can give. No javac is found this way, so the
# JVM-side framework classes are not built.
jni_include = get_option('jni_include')
if jni_include != ''
  if not import('fs').exists(jni_include / 'jni.h')
    error('-Djni_include=' + jni_include + ': no jni.h there')
  endif
  jni_dep = declare_dependency(
    compile_args : ['-I' + jni_include, '-I' + jni_include / 'linux'],
  )
  have_jni = true
  message('JNI headers from -Djni_include=' + jni_include + ' (no JDK looked for)')
endif
java_prog = find_program('java', required : false)
if jni_include == '' and java_prog.found()
  jprops = run_command(java_prog, '-XshowSettings:properties', '-version',
                       check : false).stderr()
  parts = jprops.split('java.home = ')
  if parts.length() > 1
    java_home = parts[1].split('\n')[0].strip()
  endif
endif
jvm_libjvm_path = ''
if java_home != '' and import('fs').exists(java_home / 'include' / 'jni.h')
  jvm_so_dir = java_home / 'lib' / 'server'
  if import('fs').exists(jvm_so_dir / 'libjvm.so')
    # Headers only — do NOT link libjvm into the binary. The JVM fallback backend
    # (--vm=jvm) dlopen()s libjvm.so at runtime with RTLD_LOCAL, so the host HotSpot's
    # JVM_* symbols never enter the global scope. Linking it here (DT_NEEDED) loaded it
    # into every run, including --vm=art, where AOSP's libopenjdk.so then bound JVM_*
    # (e.g. Runtime.maxMemory -> JVM_MaxMemory) to the host HotSpot instead of AOSP's
    # libopenjdkjvm.so and crashed calling into an uninitialized HotSpot.
    jni_dep = declare_dependency(
      compile_args : ['-I' + java_home / 'include',
                      '-I' + java_home / 'include' / 'linux'],
    )
    # The direct -ljvm link is reserved for standalone JVM-only tools (e.g. acl-ndk-probe
    # --realvm). The a4l binary must NOT use this — see the RTLD_LOCAL comment above.
    # Not found in a cross build: the JDK on the build machine has no libjvm for
    # the target, and a tool that needs one then leaves that part out.
    jvm_lib = cxx.find_library('jvm', dirs : [jvm_so_dir], required : false)
    have_libjvm = jvm_lib.found()
    jvm_link_dep = declare_dependency(
      dependencies : jvm_lib,
      link_args : have_libjvm ? ['-Wl,-rpath,' + jvm_so_dir] : [],
    )
    jvm_libjvm_path = jvm_so_dir / 'libjvm.so'
    have_jni = true
    message('JVM runtime backend enabled: OpenJDK at ' + java_home)
  endif
endif

# Not optional, whatever the comments above say of the JVM backend alone: the service
# bridges and the ART backend include jni.h, and a build without it stops at the first of
# them. Say so here.
if not have_jni
  error('a4l needs jni.h: a JDK whose `java` is on PATH (with lib/server/libjvm.so), or -Djni_include=<dir>')
endif

# What follows is optional, and each part has a feature option of its name (meson.options):
# `auto` builds it when its dependencies are found, `enabled` makes a missing dependency an
# error, `disabled` leaves it out whatever is installed.
#
# audio/ backend: PipeWire when present (the AudioTrack sink actually plays);
# otherwise audio/ builds with only the counting/null sink (headless, deterministic).
pw_dep = dependency('libpipewire-0.3', required : get_option('pipewire'))
have_pipewire = pw_dep.found()
# ALSA: the device backend for a system with no PipeWire (an embedded board). alsa-lib is
# LGPL-2.1, linked dynamically. Chosen at run time; see make_device_sink() in audio/audio.cpp.
alsa_dep = dependency('alsa', required : get_option('alsa'))
have_alsa = alsa_dep.found()
# libcamera: the host's cameras behind android.hardware.Camera (svc/camera). LGPL-2.1, linked
# dynamically, by the camera module alone (libacl-camera.so), which a4l loads when an app asks
# for a camera. Without the module, or its libcamera, a4l reports no camera.
libcamera_dep = dependency('libcamera', required : get_option('libcamera'))
have_libcamera = libcamera_dep.found()

# FFmpeg (LGPL, dynamic link — permitted per plan.md license policy): decodes SoundPool
# samples (OGG/WAV/MP3/…) to PCM. Built only when all four libs are present. We take only the
# HEADERS (compile args), not the link: SoundPool dlopen()s the libs with RTLD_LOCAL at runtime so
# FFmpeg's transitive system OpenSSL never enters the global symbol scope (it would otherwise
# interpose on AOSP conscrypt's BoringSSL and crash NativeCrypto.<clinit>).
ff_full = [
  dependency('libavcodec', required : get_option('ffmpeg')),
  dependency('libavformat', required : get_option('ffmpeg')),
  dependency('libavutil', required : get_option('ffmpeg')),
  dependency('libswresample', required : get_option('ffmpeg')),
]
have_ffmpeg = ff_full[0].found() and ff_full[1].found() and ff_full[2].found() and ff_full[3].found()
# GStreamer (LGPL-2.1-or-later, dynamic link): the video decoder where FFmpeg has no hardware
# one. The highest-ranked installed decoder for the codec is used, so the SoC vendor's
# decoder is reached with no vendor code here. Built only when all four libs are present.
gst_full = [
  dependency('gstreamer-1.0', version : '>=1.16', required : get_option('gstreamer')),
  dependency('gstreamer-app-1.0', required : get_option('gstreamer')),
  dependency('gstreamer-video-1.0', required : get_option('gstreamer')),
  dependency('gstreamer-allocators-1.0', required : get_option('gstreamer')),
]
have_gst = gst_full[0].found() and gst_full[1].found() and gst_full[2].found() and gst_full[3].found()
# dmabuf-codec (MIT): hardware decode engines behind one interface, each handing out its
# frames as dma-bufs. The route to a decoder on a device where FFmpeg has no hardware device:
# V4L2 stateful and stateless, and OpenMAX IL where the decoder is behind a vendor's core. It
# links nothing of the device's; the OpenMAX core and libva are loaded at run time. Optional:
# without it the GStreamer and FFmpeg engines remain.
dmabuf_codec_dep = dependency('dmabuf-codec',
  fallback : ['dmabuf-codec', 'dmabuf_codec_dep'],
  required : get_option('dmabuf_codec'),
  default_options : ['tests=disabled', 'werror=false'])
have_dmabuf_codec = dmabuf_codec_dep.found()
# media/'s FFmpeg parts are compiled once for each major version of FFmpeg, whose structs differ:
# for the one installed here, and for those -Dffmpeg_majors names, whose headers come from
# subprojects/ffmpeg-headers-*.wrap. A system update to one of them then needs no new a4l.
ff_builds = {}
ff_conf = configuration_data()
if have_ffmpeg
  ff_dep = []
  foreach d : ff_full
    ff_dep += d.partial_dependency(compile_args : true, includes : true)
  endforeach
  ff_here = cxx.get_define('LIBAVCODEC_VERSION_MAJOR',
                           prefix : '#include <libavcodec/avcodec.h>', dependencies : ff_dep).strip()
  foreach release, major : {'9' : '63', '8' : '62', '7' : '61', '6' : '60', '5' : '59', '4' : '58'}
    if major == ff_here
      ff_builds += {major : ff_dep}
    elif release in get_option('ffmpeg_majors')
      ff_builds += {major : [subproject('ffmpeg-headers-' + release).get_variable('headers_dep')]}
    endif
  endforeach
  if ff_builds.keys().length() == 0 or ff_here not in ff_builds
    error('FFmpeg with libavcodec ' + ff_here + ' is not one a4l knows (58 to 63)')
  endif
  message('FFmpeg: built for libavcodec ' + ', '.join(ff_builds.keys()))
endif
ff_each = ''
ff_newest = ''
foreach major, deps : ff_builds
  ff_each += 'X(' + major + ', __VA_ARGS__) '
  ff_conf.set('ACL_FF_HAVE_' + major, 1)
endforeach
foreach release, major : {'9' : '63', '8' : '62', '7' : '61', '6' : '60', '5' : '59', '4' : '58'}
  if major in ff_builds and ff_newest == ''
    ff_newest = '#define ACL_FF_NEWEST ff' + major
  endif
endforeach
ff_conf.set('each', ff_each.strip())
ff_conf.set('newest', ff_newest)

# wm/ windowing backend: wayland-cxx-scanner (wcs) CRTP bindings over wayland-client
# (plan.md Addendum A02). wcs is consumed as a prebuilt artifact: its scanner tool
# generates C++ protocol headers and its header-only wl/ framework provides the CRTP
# proxy classes + xdg-shell tables. When wcs + wayland-client + wayland-protocols are
# all present, wm/ builds the real Wayland shm presenter; otherwise wm/ is a stub and
# the Tier-C presentation test is skipped.
have_wcs = false
wcs_scanner = disabler()
wcs_dep = declare_dependency()   # empty no-op placeholder (wl/ header include added below)
wayland_opt = get_option('wayland')
wayland_dep = dependency('wayland-client', required : wayland_opt)
wayland_cursor_dep = dependency('wayland-cursor', required : wayland_opt)  # wl::CursorManager (set_cursor)
# The test compositor only: never required, and left out with the presenter.
wayland_server_dep = dependency(wayland_opt.disabled() ? '' : 'wayland-server', required : false)
xkbcommon_dep = dependency('xkbcommon', required : wayland_opt)  # wcs KeyboardHandler (keymap + keysyms)
wl_scanner_dep = dependency('wayland-scanner', required : wayland_opt)
wp_dep = dependency('wayland-protocols', required : wayland_opt)
fs = import('fs')
# wcs is resolved in three steps, first hit wins:
#   1. -Dwcs_root=<path>                      an out-of-tree checkout
#   2. ../wayland-cxx-scanner                 a sibling checkout
#   3. subprojects/wayland-cxx-scanner.wrap   the pinned wrap, built by Meson
# 1 and 2 are the wcs-developer paths (edit wcs, rebuild it, rebuild a4l against it) and
# need a scanner binary already built at <root>/build/src/wayland-cxx-scanner. 3 is what
# every other checkout gets and needs nothing on the machine beyond the wayland, wayland-
# protocols and xkbcommon dev packages — Meson clones the pin and builds the scanner.
wcs_root = get_option('wcs_root')
wcs_origin = ''
wcs_include = ''
if wcs_root == ''
  cand = meson.project_source_root() / '..' / 'wayland-cxx-scanner'
  if fs.exists(cand / 'include' / 'wl' / 'proxy_impl.hpp')
    wcs_root = cand
  endif
endif
if wayland_dep.found() and wl_scanner_dep.found() and wp_dep.found() and xkbcommon_dep.found()
  if wcs_root != ''
    wcs_scanner_bin = wcs_root / 'build' / 'src' / 'wayland-cxx-scanner'
    if fs.exists(wcs_scanner_bin) and fs.exists(wcs_root / 'include' / 'wl' / 'proxy_impl.hpp')
      wcs_scanner = find_program(wcs_scanner_bin, required : false)
      if wcs_scanner.found()
        have_wcs = true
        wcs_include = wcs_root / 'include'
        wcs_origin = wcs_root
      endif
    else
      warning('wcs checkout at ' + wcs_root
        + ' has no built scanner (build/src/wayland-cxx-scanner); using the pinned wrap instead')
    endif
  endif
  if not have_wcs
    # required : false so an offline setup, or one run with --wrap-mode=nodownload, still
    # configures: wm/ falls back to the stub presenter instead of failing the build.
    wcs_sp = subproject(
      'wayland-cxx-scanner',
      required : false,
      default_options : [
        'tests=false', 'examples=false',
        # Nothing of wcs is a4l's to install: not the scanner, and not the wl/ headers
        # and wayland-cxx.pc.
        'install_tool=false', 'install_headers=false',
        'ime_backend=text-input-v3',  # a4l selects the facade itself (src/wm/meson.build)
        'werror=false',               # an upstream warning must not fail a consumer build
      ],
    )
    if wcs_sp.found()
      wcs_scanner = wcs_sp.get_variable('scanner_exe')
      have_wcs = true
      wcs_include = meson.project_source_root() / 'subprojects' / 'wayland-cxx-scanner' / 'include'
      wcs_origin = 'subprojects/wayland-cxx-scanner (pinned wrap)'
    endif
  endif
endif
if wayland_opt.enabled() and not have_wcs
  error('-Dwayland=enabled: no wayland-cxx-scanner (a built checkout at -Dwcs_root, or the wrap)')
endif
if have_wcs
  # wcs's wl/ framework is header-only; pass its include dir as a -I compile arg (like
  # jni_dep for the external JDK) — an absolute out-of-tree path can't go through
  # include_directories().
  wcs_dep = declare_dependency(compile_args : ['-I' + wcs_include])
  wl_proto_dir = wp_dep.get_variable('pkgdatadir')
  wl_core_xml = wl_scanner_dep.get_variable('pkgdatadir') / 'wayland.xml'
  xdg_shell_xml = wl_proto_dir / 'stable' / 'xdg-shell' / 'xdg-shell.xml'
  presentation_time_xml = wl_proto_dir / 'stable' / 'presentation-time' / 'presentation-time.xml'
  linux_dmabuf_xml = wl_proto_dir / 'unstable' / 'linux-dmabuf' / 'linux-dmabuf-unstable-v1.xml'
  text_input_v3_xml = wl_proto_dir / 'unstable' / 'text-input' / 'text-input-unstable-v3.xml'
  fractional_scale_xml = wl_proto_dir / 'staging' / 'fractional-scale' / 'fractional-scale-v1.xml'
  viewporter_xml = wl_proto_dir / 'stable' / 'viewporter' / 'viewporter.xml'
  xdg_foreign_xml = wl_proto_dir / 'unstable' / 'xdg-foreign' / 'xdg-foreign-unstable-v2.xml'
  idle_inhibit_xml = wl_proto_dir / 'unstable' / 'idle-inhibit' / 'idle-inhibit-unstable-v1.xml'
  xdg_output_xml = wl_proto_dir / 'unstable' / 'xdg-output' / 'xdg-output-unstable-v1.xml'
  message('wm/ Wayland presenter enabled: wcs at ' + wcs_origin)
endif

# ADR-4 / A02.2: the single pinned Skia build, shared with wcs (no ODR duplication),
# consumed as prebuilt archives from a prefix (lib/*.a + include/core/...), the same way
# wcs's examples do. skia_prefix option, else auto-detect the pinned standalone install.
have_skia = false
skia_dep = declare_dependency()   # empty no-op placeholder
skia_opt = get_option('skia')
skia_prefix = skia_opt.disabled() ? '' : get_option('skia_prefix')
if skia_prefix == '' and not skia_opt.disabled()
  # No vendored Skia and no pkg-config for it, so the prefix is searched for. Order:
  # $ACL_SKIA_PREFIX, then the conventional install locations. Build one with wcs's
  # scripts/build-skia.sh (chrome/m150 — the shared pin, see third_party/skia/METADATA).
  _env_skia = run_command('sh', '-c', 'printf %s "${ACL_SKIA_PREFIX:-}"', check : false).stdout()
  _home = run_command('sh', '-c', 'printf %s "${HOME:-}"', check : false).stdout()
  _skia_cands = []
  if _env_skia != ''
    _skia_cands += _env_skia
  endif
  if _home != ''
    _skia_cands += [_home / '.local' / 'skia-m150', _home / '.local' / 'skia']
  endif
  _skia_cands += [
    meson.project_source_root() / '..' / 'skia-m150',
    '/opt/skia-m150',
    '/usr/local/skia-m150',
  ]
  foreach cand : _skia_cands
    if skia_prefix == '' and fs.exists(cand / 'include' / 'core' / 'SkCanvas.h')
      skia_prefix = cand
    endif
  endforeach
endif
if skia_prefix != '' and fs.exists(skia_prefix / 'include' / 'core' / 'SkCanvas.h') and fs.exists(skia_prefix / 'lib')
  cxx = meson.get_compiler('cpp')
  # is_official_build Skia keeps bundled third-party in separate archives with circular
  # refs; link every .a in one --start-group so archive order does not matter.
  _ls = run_command('sh', '-c', 'ls "' + skia_prefix / 'lib' + '"/*.a 2>/dev/null', check : false)
  _archives = _ls.stdout().strip().split('\n')
  if _archives.length() > 0 and _archives[0] != ''
    # lld resolves archives in any order and rejects a group nested inside the one Meson
    # puts around static libraries, so it gets the bare list.
    _group = cxx.get_linker_id() != 'ld.lld'
    _linkargs = _group ? ['-Wl,--start-group'] : []
    foreach a : _archives
      if a != ''
        _linkargs += a
      endif
    endforeach
    if _group
      _linkargs += ['-Wl,--end-group']
    endif
    _sysdeps = [dependency('threads')]
    foreach s : ['dl', 'freetype2', 'fontconfig']
      _d = (s == 'dl') ? cxx.find_library('dl', required : false) : dependency(s, required : false)
      if _d.found()
        _sysdeps += _d
      endif
    endforeach
    # Skia headers reference each other as "include/core/..."; -isystem the prefix root
    # keeps them out of -Werror.
    skia_dep = declare_dependency(
      compile_args : ['-isystem', skia_prefix],
      link_args : _linkargs,
      dependencies : _sysdeps,
    )
    have_skia = true
    message('gfx/ Skia backend enabled: pinned Skia at ' + skia_prefix)
  endif
endif

if skia_opt.enabled() and not have_skia
  error('-Dskia=enabled: no Skia prefix with include/core/SkCanvas.h and lib/*.a (-Dskia_prefix)')
endif

# gfx/ GPU present path (P2.4): Skia's Ganesh Vulkan backend rendering into dma-buf-
# exported VkImages, patterned after wcs's skia-vulkan-dmabuf example (ADR-4). The pinned
# Skia is built skia_use_vulkan=true, so this needs the system Vulkan + vulkan-hpp, plus
# libdrm for the dma-buf format/modifier constants (drm_fourcc.h: DRM_FORMAT_XRGB8888,
# DRM_FORMAT_MOD_LINEAR) the V2 export path names. When absent, gfx/ is the software/
# CPU-Skia rasterizer only. (drm_syncobj explicit sync is a later, separately-gated add.)
# drm-cxx (MIT, sibling checkout via subprojects/drm-cxx symlink): the KMS-direct scanout backend for
# the split-process present sink (wm/present_sink DrmScanout, docs/split-process-art.md S2) — the
# appliance/automotive path (no compositor). Optional: when absent, the sink stays Null. Build its
# heavy/irrelevant features off.
drm_cxx_dep = dependency('drm-cxx',
  fallback : ['drm-cxx', 'drm_cxx_dep'],
  required : get_option('drm_cxx'),
  default_options : ['tests=false', 'vulkan=false', 'examples=false', 'benchmarks=false'])
have_drm_cxx = drm_cxx_dep.found()
if have_drm_cxx
  message('wm/ drm-cxx KMS scanout present sink enabled')
endif

have_vulkan = false
vulkan_dep = declare_dependency()
libdrm_dep = declare_dependency()
vulkan_opt = get_option('vulkan')
if vulkan_opt.enabled() and not have_skia
  error('-Dvulkan=enabled: the Vulkan present path is Skia\'s, and there is no Skia (-Dskia_prefix)')
endif
if have_skia
  vulkan_dep = dependency('vulkan', required : vulkan_opt)
  libdrm_dep = dependency('libdrm', required : vulkan_opt)  # drm_fourcc.h format/modifier fourccs
  # vulkan-hpp (vulkan/vulkan.hpp) rides on the same package but isn't always installed.
  if vulkan_dep.found() and libdrm_dep.found() and cxx.has_header('vulkan/vulkan.hpp', dependencies : vulkan_dep)
    have_vulkan = true
    message('gfx/ Ganesh Vulkan present path enabled (vulkan + vulkan-hpp + libdrm)')
  elif vulkan_opt.enabled()
    error('-Dvulkan=enabled: vulkan/vulkan.hpp (vulkan-hpp) is not installed')
  endif
endif

# The host GL device (gfx/gl_egl.cpp): headless GPU OpenGL ES on a DRM render node via
# gbm, the native underside of an app's GLSurfaceView (com.google.android.gles_jni.
# EGLImpl + android.opengl.GLES20 run on host Mesa). Needs EGL + GLESv2 + gbm + libdrm
# (drm_fourcc.h). When any is absent the GLSurfaceView path is compiled out (apps that
# need it hit the same UnsatisfiedLinkError as before, just reported).
have_gl = false
egl_dep = declare_dependency()
glesv2_dep = declare_dependency()
gbm_dep = declare_dependency()
wl_egl_dep = declare_dependency()
gl_opt = get_option('gl')
gl_libdrm_dep = dependency('libdrm', required : gl_opt)
if gl_libdrm_dep.found()
  egl_dep = dependency('egl', required : gl_opt)
  glesv2_dep = dependency('glesv2', required : gl_opt)
  gbm_dep = dependency('gbm', required : gl_opt)
  wl_egl_dep = dependency('wayland-egl', required : gl_opt)  # wl_egl_window (Wayland backend)
  if egl_dep.found() and glesv2_dep.found() and gbm_dep.found() and wl_egl_dep.found()
    have_gl = true
    message('gfx/ host GL device enabled (EGL + GLESv2 + gbm + wayland-egl — GLSurfaceView path)')
  endif
endif

# svc/net connectivity backend: a host D-Bus daemon (systemd-networkd on desktop,
# ConnMan on device, NetworkManager elsewhere) is translated to android.net.
# ConnectivityManager state. sdbus-c++ (LGPL-2.1, dynamically linked = policy-OK)
# is the D-Bus client. When absent, svc/net is the Null backend (offline default).
# The code uses the strong types of the 2.x API (sdbus::ServiceName and the like).
# A system without sdbus-c++ 2.x builds it from subprojects/sdbus-c++.wrap, as a shared
# library; sdbus_libsystemd_api builds it for an older libsystemd than the sysroot's.
# allow_fallback: Meson does not fall back to a wrap for a dependency that is not required.
sdbus_dep = dependency('sdbus-c++', version : '>= 2.0.0', required : get_option('sdbus'),
                       allow_fallback : true,
                       default_options : ['libsystemd_api=@0@'.format(get_option('sdbus_libsystemd_api'))])
have_sdbus = sdbus_dep.found()
sdbus_found_dep = sdbus_dep  # as found, for what asks where it came from (tests/integration)
net_backend = get_option('net_backend')
if have_sdbus
  message('svc/net D-Bus connectivity backend enabled (sdbus-c++ ' + sdbus_dep.version() + ', mode=' + net_backend + ')')
  # sdbus-c++ runs its event loop on a thread of its own. A static sdbus-c++ found through
  # pkg-config lists libpthread only in Libs.private, which meson does not read here, and
  # glibc before 2.34 keeps pthread_create there: everything that links sdbus-c++ links threads.
  sdbus_dep = declare_dependency(dependencies : [sdbus_found_dep, dependency('threads')],
                                 version : sdbus_dep.version())
endif

# svc/keystore: android.security.keystore AndroidKeyStore over the freedesktop Secret Service
# (libsecret -> gnome-keyring / KWallet, LGPL-2.1 dynamic = policy-OK). Key MATERIAL persists in the
# login keyring (encrypted at rest, keyring-unlock as the user-auth gate); the crypto itself runs
# in-process via conscrypt. GObject/glib based (not sdbus). Absent -> in-memory Null backend.
secret_dep = dependency('libsecret-1', required : get_option('secret'))
have_secret = secret_dep.found()
if have_secret
  message('svc/keystore Secret Service backend enabled (libsecret ' + secret_dep.version() + ')')
endif

# pkg/ APK signature verification (ADR-0009 C1): OpenSSL's libcrypto (Apache-2.0 from 3.0) supplies
# SHA-2, RSA, ECDSA and X.509 parsing. Only its headers are used at build time: libcrypto.so.3 is
# loaded privately at run time (src/pkg/crypto_dl.cpp), because linking it would shadow the
# BoringSSL that host ART loads into the same process. Absent at either time -> the verifier
# reports "unavailable" and checks nothing, which `--verify=require` treats as a refusal.
crypto_dep = dependency('libcrypto', version : '>= 3.0', required : get_option('crypto'))
have_libcrypto = crypto_dep.found()
if have_libcrypto
  message('pkg APK signature verification enabled (libcrypto ' + crypto_dep.version() + ')')
endif

conf = configuration_data()
conf.set('ACL_VERSION', '"' + meson.project_version() + '"')
# Where `meson install` puts what a4l loads by name at run time (libsoundpool.so). An
# install path, so the same on the machine that runs a4l as on the one that built it.
conf.set('ACL_PKGLIBDIR', '"' + get_option('prefix') / get_option('libdir') / 'a4l' + '"')
conf.set10('ACL_PROFILE_AUTOMOTIVE', profile_automotive)
conf.set10('ACL_HAVE_JNI', have_jni)
conf.set10('ACL_HAVE_PIPEWIRE', have_pipewire)
conf.set10('ACL_HAVE_ALSA', have_alsa)
conf.set_quoted('ACL_MODULE_DIR', get_option('prefix') / get_option('libdir') / 'a4l')
conf.set10('ACL_HAVE_DRM_CXX', have_drm_cxx)
conf.set10('ACL_HAVE_FFMPEG', have_ffmpeg)
conf.set10('ACL_HAVE_GST', have_gst)
conf.set10('ACL_HAVE_DMABUF_CODEC', have_dmabuf_codec)
conf.set10('ACL_HAVE_WCS', have_wcs)
conf.set10('ACL_HAVE_SKIA', have_skia)
conf.set10('ACL_HAVE_VULKAN', have_vulkan)
conf.set10('ACL_HAVE_GL', have_gl)
# posix_spawn_file_actions_addclosefrom_np is glibc 2.34. The split parent lists and closes the
# descriptors itself on an older one.
conf.set10('ACL_HAVE_SPAWN_CLOSEFROM',
           cxx.has_function('posix_spawn_file_actions_addclosefrom_np',
                            prefix : '#define _GNU_SOURCE\n#include <spawn.h>'))
# gbm_surface_create_with_modifiers2 (modifiers and usage flags together) is Mesa 21.3. An
# older gbm has the call without flags, which is used in its place.
conf.set10('ACL_HAVE_GBM_SURFACE_MODIFIERS2',
           have_gl and cxx.has_function('gbm_surface_create_with_modifiers2',
                                        prefix : '#include <gbm.h>', dependencies : gbm_dep))
conf.set10('ACL_HAVE_SDBUS', have_sdbus)
# The broker's systemd user units: files only. Where they are not installed the broker is
# started by `a4l open` and `a4l run` themselves (broker.h, start_broker).
systemd_dep = dependency('systemd', required : get_option('systemd_units'))
have_systemd_units = systemd_dep.found()
if have_systemd_units
  systemd_user_unit_dir = systemd_dep.get_variable('systemduserunitdir',
                                                   pkgconfig_define : ['prefix', get_option('prefix')])
  install_data('src/broker/systemd/a4l-broker.socket', install_dir : systemd_user_unit_dir)
  configure_file(input : 'src/broker/systemd/a4l-broker.service.in',
                 output : 'a4l-broker.service',
                 configuration : {'bindir' : get_option('prefix') / get_option('bindir')},
                 install : true,
                 install_dir : systemd_user_unit_dir)
endif
# The broker's name on the session bus (src/broker/bus_name.h): a service file by which the
# bus starts it. Without sdbus the broker cannot take the name, and the bus would wait on it.
dbus1_dep = dependency('dbus-1', required : get_option('bus_activation').enabled() and have_sdbus)
have_bus_activation = have_sdbus and dbus1_dep.found() and not get_option('bus_activation').disabled()
if get_option('bus_activation').enabled() and not have_sdbus
  error('bus_activation needs sdbus')
endif
if have_bus_activation
  configure_file(input : 'src/broker/systemd/io.github.android_4_linux.a4l.Broker.service.in',
                 output : 'io.github.android_4_linux.a4l.Broker.service',
                 configuration : {
                   'bindir' : get_option('prefix') / get_option('bindir'),
                   'systemd_service' : have_systemd_units ? 'SystemdService=a4l-broker.service' : '',
                 },
                 install : true,
                 install_dir : dbus1_dep.get_variable('session_bus_services_dir',
                                                      pkgconfig_define : ['datadir', get_option('prefix') / get_option('datadir')]))
endif
# The modem is ModemManager's, over D-Bus. Location has sources with no D-Bus in them (gpsd,
# replay), so it stands without sdbus; GeoClue2 is its D-Bus source, and the satellites and
# sentences of a receiver behind ModemManager need the modem too.
if get_option('modem').enabled() and not have_sdbus
  error('-Dmodem=enabled needs sdbus-c++ (-Dsdbus)')
endif
have_modem = have_sdbus and not get_option('modem').disabled()
have_location = not get_option('location').disabled()
have_geoclue = have_location and have_sdbus
have_modem_gnss = have_geoclue and have_modem
conf.set10('ACL_HAVE_MODEM', have_modem)
conf.set10('ACL_HAVE_LOCATION', have_location)
conf.set10('ACL_HAVE_GEOCLUE', have_geoclue)
conf.set10('ACL_HAVE_MODEM_GNSS', have_modem_gnss)
# Files only, with no library behind them: off is for a system whose shell reads no desktop
# entries (a kiosk, a head unit), where they would lie unused.
have_desktop_entry = not get_option('desktop_entry').disabled()
conf.set10('ACL_HAVE_DESKTOP_ENTRY', have_desktop_entry)
conf.set10('ACL_FILE_CHOOSER_ZENITY', get_option('file_chooser') == 'zenity')
# The GLSurfaceView present path (jvm_vm.cpp, media_codec_jni.cpp) calls wm::present_gl_loop,
# wm::active_video_presenter and create_gl_session_core, which exist only with the wcs
# presenter and the Ganesh Vulkan device. Host GL alone is not enough to compile it.
conf.set10('ACL_GL_PRESENT', have_gl and have_vulkan and have_wcs)
conf.set10('ACL_HAVE_SECRET', have_secret)
conf.set10('ACL_HAVE_LIBCRYPTO', have_libcrypto)
# Connectivity backend build mode: auto (compile all, probe the bus) | networkd |
# networkmanager | connman | null. Backends whose macro is 0 are compiled out.
conf.set10('ACL_NET_NETWORKD', have_sdbus and (net_backend == 'auto' or net_backend == 'networkd'))
conf.set10('ACL_NET_NETWORKMANAGER', have_sdbus and (net_backend == 'auto' or net_backend == 'networkmanager'))
conf.set10('ACL_NET_CONNMAN', have_sdbus and (net_backend == 'auto' or net_backend == 'connman'))
# javac matched to the detected libjvm (same java_home), for the DEX->JVM
# converter. Empty when no JDK; the converter then needs an explicit path.
# -Djavac= and -Dlibjvm= name them instead: what is detected is a path on the build
# machine, which is not where a packaged a4l runs. `libjvm.so` leaves it to the loader.
baked_javac = get_option('javac')
if baked_javac == '' and have_jni and java_home != ''
  baked_javac = java_home / 'bin' / 'javac'
endif
conf.set('ACL_JAVAC', '"' + baked_javac + '"')
# Path to the host libjvm.so, dlopen()ed with RTLD_LOCAL by the --vm=jvm backend so its
# HotSpot symbols stay out of the global scope. Empty when no JDK.
baked_libjvm = get_option('libjvm')
if baked_libjvm == ''
  baked_libjvm = jvm_libjvm_path
endif
conf.set('ACL_JVM_LIBJVM', '"' + baked_libjvm + '"')

# Public config header consumed across modules.
configure_file(
  output : 'acl_config.h',
  configuration : conf,
)
configure_file(
  input : 'src/media/ff_majors.h.in',
  output : 'ff_majors.h',
  configuration : ff_conf,
)
config_inc = include_directories('.')

# Public module headers are included as "<module>/<header>.h" off the src root.
core_inc = include_directories('src')

# --- Dependencies -------------------------------------------------------------
# Heavy vendored deps (Skia via GN, AOSP via Soong) are consumed as prebuilt
# imported artifacts and wired in per subsystem as they land — see
# third_party/*/METADATA. The AOSP APK/resource stack (libziparchive,
# libandroidfw) is not vendored yet; Phase 1 pkg/ uses a zlib-backed reader
# behind an interface until it lands.
#
# Phase 1 runtime-spine dependencies (present on a normal Linux host):
# fmt's floor is stated here rather than inherited from whatever the host happens to
# ship. Unbounded, `dependency('fmt')` resolved to 9.1.0 on the pinned runner image and
# 11.2.0 on a current Fedora -- two majors apart -- and the only reason that was safe is
# that nobody had moved either one. The floor is the oldest version this tree is actually
# built against, on every push, not the oldest that might work. There is deliberately no
# ceiling: an upper bound would be a guess about fmt 12, and a packager cannot satisfy a
# guess.
fmt_dep  = dependency('fmt', version : '>= 9.1.0')  # log facade backend (spdlog/DLT sinks come later)
zlib_dep = dependency('zlib')     # APK (zip) inflate in pkg/

# Later subsystems add their system libs here as they are implemented, e.g.:
#   wayland_client = dependency('wayland-client')

# --- Source tree --------------------------------------------------------------
# Each module subdir appends its static_library to `module_libs`, which the
# shell executable links. subdir() shares this scope, so the appends propagate.
module_libs = []
# The wm/ test compositor is built under src/wm (where the wcs/wayland-server
# deps live) but consumed by tests/ (which runs later); a disabler default keeps
# the variable defined when it isn't built. Tests using it are guarded to match.
close_compositor = disabler()
# Automotive hosts build BEFORE src so their libs (e.g. host_media_lib) exist when
# src/runtime links against them and when src/shell links module_libs. Under the
# phone profile these are absent and the runtime's uses are #if'd out.
host_media_lib = []
host_cal_lib = []
if profile_automotive
  subdir('hosts')
endif

# The android.* boot classpath (ADR-0002), staged before src/ so the shell can bake
# in its path as the default --framework.
# A tool copied next to a4l finds the shared libraries staged beside it in a4l-lib/ (a vendored
# libsdbus-c++, a board build's libc++), as a4l does: tools/stage-a4l-libs.sh puts them there.
a4l_lib_rpath = '$ORIGIN/a4l-lib'

subdir('framework')

subdir('src')

if build_tests
  subdir('tests')
endif

summary({
  'automotive profile' : profile_automotive,
  'tests'              : build_tests,
  'cpp_std'            : get_option('cpp_std'),
  'file chooser'       : get_option('file_chooser'),
  'desktop entries'    : have_desktop_entry,
  'systemd user units' : have_systemd_units,
  'bus activation'     : have_bus_activation,
}, section : 'a4l')
