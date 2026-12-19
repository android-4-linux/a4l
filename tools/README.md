<!-- SPDX-License-Identifier: Apache-2.0 -->
# tools/

What builds, stages, runs and measures a4l outside the Meson build. Each script says what it
needs and how to call it in the comment at its top; this file says which one to reach for.

## Running an app

- **`run-apk.sh` — run an unmodified APK on the host-ART backend (dev harness).** The interactive
  counterpart to the `tests/integration/run_*_art_test.py` tests: it assembles the framework boot
  classpath, compiles `framework/acl_host` and performs the **boot-vs-app classpath split** that
  the framework shims require (see `docs/framework-bootstrap.md` A1.1), then `a4l run <apk>
  --vm=art`. Needs a host ART build (`$ACL_ART_HOME`) and the AOSP host toolchain; exits 77 (skip)
  when absent. Example: `ACL_ART_HOME=… tools/run-apk.sh app.apk --present`. The framework
  runs from a boot image built for that classpath (`build-boot-image.sh`, built when missing or
  stale; `ACL_USE_BOOT_IMAGE=0` runs without). With `ACL_AOT=1` the app's own code is compiled
  ahead of time first, with the baseline profile its APK carries (`a4l profile` rewrites it in
  the version this ART reads); `ACL_AOT_FILTER=speed` compiles all of it instead. The compiled
  code goes where ART looks: `oat/x86_64/` beside the APK, or `$ANDROID_DATA/dalvik-cache` when
  the APK's directory is read-only. App bundles (`.apkm`, `.apks`, `.xapk`) are not compiled
  yet: they run from a new copy each time.
- **`desktop-entry.sh` - write or remove an APK's desktop entry and icon.** `install <app.apk>`
  writes `<package>.desktop` and a 256-pixel icon under `$XDG_DATA_HOME`, so the desktop has a
  name and an icon for the app's window, its notifications and its launcher; the entry starts
  the app with `run-apk.sh` from this checkout. `remove <app.apk | package>` (or `uninstall`)
  deletes both; by package it needs neither the APK nor host ART. It reads the APK's manifest
  and resources and runs none of its code, and leaves alone an entry it did not write.
  `install` also compiles the app (`run-apk.sh`, `ACL_AOT`), and the entry starts it with
  `ACL_AOT=1`, which compiles it again first when the APK or the boot image has changed.
  `install` needs what `run-apk.sh` needs.
- **`shot-app.sh` - save the frame a4l rendered.** `shot-app.sh <apk> <out.png> <wayland-display>`
  runs an APK on the GPU present path against one named compositor and writes the first
  presented frame. The picture comes from a4l, so the compositor needs no screenshot protocol.
- **`build-boot-image.sh` - build the ART boot image for a4l's boot classpath.** `run-apk.sh`
  calls it when the image is missing or a boot classpath jar is newer.
- **`gen-cacerts.sh` - write the CA store conscrypt reads**, from the host's own public roots.
  Without it every HTTPS connection an app makes is refused.
- **`gps-track.py` - a track as a gpsd capture**, for the location replay source
  (`ACL_LOCATION=file:<capture>`): from a Garmin FIT activity, a TCX or GPX file, or a made-up
  track. Standard library only. See `docs/pi-location.md`.

## Staging for a board

- **`stage-bionic-runtime.sh` - stage the bionic linker and libraries** an app's NDK libraries
  load against, with a4l's own `libandroid.so`, EGL and GLES forwarders. `ACL_BIONIC_ARCH=arm64`
  stages for arm64. `elf-set-symbolic.sh` is its helper.
- **`assemble-arm64-art.sh` - assemble an arm64 `ACL_ART_HOME` tree** from an AOSP tree that
  has built host ART for arm64, to copy to the board.
- **`stage-arm64-framework.sh` - stage the framework jars, a4l's two dex jars, resources and a
  font** beside that tree. All of it is dex or data and comes from the x86-64 build.
- **`stage-a4l-libs.sh` - a4l and the shared libraries a board may not have**, in one directory:
  `a4l`, and in `a4l-lib/` (a4l's rpath) a vendored `libsdbus-c++.so.2` and, from a cross build
  with `cross/arm64-glibc-clang.ini`, LLVM's `libc++.so.1`, `libc++abi.so.1` and
  `libunwind.so.1`, with their license texts.
- **`compile-app.sh` - compile an app's own code for a board**, against the runtime staged for
  it with `stage-runtime.sh --boot-image`. `--location` is where the APK is on the board; the
  `oat/` directory it writes goes beside the APK there. It takes the baseline profile the APK
  carries, or all of the code with `--filter speed`. What was compiled for another APK or
  runtime is not used, so do it again when either changes.
- **`pi-build.sh` - build a4l on a Raspberry Pi itself**, on Debian or Raspberry Pi OS trixie.
- **`aosp/`** - what a4l builds inside an AOSP tree, each with its own README: the patches
  (`patches/`), host ART for arm64 glibc (`glibc-arm64/`), the bionic ART host for the
  split-process path (`art-host/`), a4l's `android.graphics` and GLES natives (`graphics_jni/`,
  `gles_jni/`), and the pinned manifest (`manifests/`).

## App data

- **`split-app-storage.sh`** - gives an app whose data is from an older a4l the second,
  device-protected storage that a new app has (`user_de` in its data directory). It copies; close
  the app first.

## Generators

Each writes a file that is checked in. Run one when its input changes, and commit the result.

- **`gen-gl-forwarders.py`** - the bionic-side EGL and GLES forwarders to host Mesa
  (`src/ndk/bionic/acl_egl_fwd.c`, `acl_gles_fwd.c`) and their symbol table. Add a GL function an
  app needs to its list.
- **`gen-gles-route.py`** - the wrappers that run Java GL calls on the thread native GL uses.
- **`gen-bionic-offsets.sh`** - bionic's internal struct offsets, from `bionic_offsets_probe.cpp`.
  They must describe the same bionic that `stage-bionic-runtime.sh` stages.
- **`gen-root-context.py`** - `RootContext.java`, the end of an app's base-context chain.
- **`host_stubs/GenStub.java`** - a concrete subclass of an abstract framework class, with
  every abstract method defaulted.

## Vendoring the framework

- **`fw_extract.py` — frameworks/base subsetting analysis (Gate G2.c).** Given the pinned AOSP
  source tree (`third_party/aosp/METADATA` → `android-13.0.0_r84`) and a seed set of packages/
  classes, it parses Java imports to compute the transitive in-tree class dependency closure,
  reports per-package class counts against a budget (R-2), and flags every edge that reaches the
  no-Binder/SystemServer denylist (the shim-at-Manager-boundary, ADR-0002). Exit 2 on a denylist
  edge, 1 over budget, 0 clean — usable as a CI gate before any code is vendored. Example:
  `tools/fw_extract.py --src <repo>/frameworks/base/core/java --seed android.util,android.os
  --budget 80 --pkg-budget android.os=40`. Import-based closure is a first-order approximation
  (captures cross-package edges exactly; fully-qualified denylist refs are additionally scanned
  inline). Verified offline by the `fw-extract` test against `tests/fixtures/fwsrc/`.
- **`vendor_framework.py` - pull the AOSP `frameworks/base` subset** into the vendored layer,
  pinned to `third_party/aosp/METADATA`. `vendor_framework.py pin` checks that every restatement
  of the AOSP tag in the tree agrees with that file; CI runs it.

## Checks and measurements

- **`audit-native-abi.py`** - checks a4l's native method tables against the framework's Java
  declarations (`@FastNative`, `@CriticalNative`, argument lists).
- **`record-seccomp.py` - record the system calls a confined app process makes.** Runs APKs
  through `run-apk.sh --split` under `strace` with the filter off and prints the calls the app
  process made, as a list or as the body of `src/confine/seccomp_allow_<arch>.inc` (ADR-0009
  C4). The output is reviewed before it is committed. Use a compositor that does not go idle
  (`weston --idle-time=0`): one that stops sending frame callbacks records the start of an app
  and nothing after it.
- **`measure-av-sync.py`** - captures a screen region and a PipeWire sink on one clock and
  reports the offset between a clip's flashes and its beeps.

## Test fixtures

- **`build-*-test-apk.py`** - each builds one small APK that a test or a manual check runs
  (GL `TextureView`, blur, elevation, outline, WebView, RecyclerView swaps, bitmap recycling,
  JIT timing).
- **`build-ndk-repro.sh`** - builds the bionic-ABI test library the NDK tests load.
- **`ndk-loader-spike/`** - the first in-process bionic linker experiment, kept for the stub
  executable `stage-bionic-runtime.sh` builds from it.

Scripts added here follow the same SPDX, provenance and DCO rules as the rest of the tree.
