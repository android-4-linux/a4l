<!-- SPDX-License-Identifier: Apache-2.0 -->
# a4l

[![ci](https://github.com/android-4-linux/a4l/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/android-4-linux/a4l/actions/workflows/ci.yml)
[![License: Apache-2.0](https://img.shields.io/badge/license-Apache--2.0-blue.svg)](LICENSE)
[![REUSE 3.3](https://img.shields.io/badge/REUSE-3.3-green.svg)](REUSE.toml)

Android apps on Linux, without an emulator and without an Android device image.

a4l runs the app, not the OS. An unmodified APK's DEX executes on real ART in one glibc process,
next to a4l's native core and the app's own NDK libraries. The app is an `xdg-toplevel` (or an
ivi-shell surface) on the compositor the product already runs. There is no second compositor, no
binder driver, no device image and no VM boundary. Apps that need each other run in a process
each and talk over a4l's own Binder, on Unix sockets. The Java framework is a vendored Apache-2.0
AOSP subset. a4l is clean-room C++23 and Apache-2.0; it shares no source with the GPL-3.0 project
that came before it.

It is meant for a Linux product that needs an Android app it does not own: an IVI head unit, a
kiosk, a panel, a workstation. It runs on x86-64 and arm64, Linux phones included.

## What runs

Seen on an x86-64 desktop and on Raspberry Pi 4 and 5 boards, as of 2026-12-18; not every app on
each. For the PinePhone Pro see below the table. The corpus row is a headless count from 2026-12-01.

| App | What works |
|---|---|
| Google Maps | The map; on x86-64 and the Pi 5 also Google sign-in; on the PinePhone Pro pan, zoom, rotate and tilt. Needs Play services beside it |
| YouTube | Home, Shorts, sound and seeking, on x86-64. Longer videos stop after about a minute |
| Sonos | Sign-in and everything tried |
| Pandora | Everything tried |
| Spotify | Works, and so does its Android Automotive build |
| WhatsApp | Sign-in, chat, audio calls |
| Telegram | Sign-in, chat, audio, embedded YouTube video |
| Microsoft Teams | Calls |
| Waze | Works |
| Zwift | Signs in and runs |
| Trailforks | Sign-in, the map with a location, activities and stats |
| SuperTuxKart 1.5 | Tutorial race, steered by touch |
| Gems of War | Plays, on x86-64, with Play services and the Play Store beside it |
| F-Droid corpus (18 apps) | 17 reach layout |

Sign-in by QR code, by email or with a Google account works. Sign-in through Facebook has not been
tested.

<img src="docs/pinephone-pro.png" width="270" alt="A test app of a4l's on a PinePhone Pro: a button that counted 14 taps, and finger strokes drawn over a moving circle">

A test app on a PinePhone Pro, in Plasma Mobile, at 60 frames a second. Its GPU has no Vulkan
driver, so Skia draws with OpenGL ES. Twenty apps drew their first screen there on 2026-12-18,
signed out, among them Google Maps, YouTube, Firefox, WhatsApp, Spotify and Teams. What works past
that screen has not been checked, except for Maps.
The phone's default CPU settings make scrolling hitch; those in
[docs/pinephone-pro.md](docs/pinephone-pro.md) help, at a cost in power.

By toolkit:

- **Compose and Views** draw through Skia (Ganesh Vulkan) into a dma-buf, with no copy. On a GPU
  without a Vulkan driver Skia draws with OpenGL ES instead; `ACL_PRESENT_GLES=1` asks for that
  anywhere, and `0` turns it off.
- **Flutter** runs on an unmodified engine. `libflutter.so` loads against a4l's `libandroid.so`
  and its EGL/GLES calls forward to host Mesa. A Flutter app with Rive animations works
  (Sonos).
- **WebView** composites through Chromium's Vulkan functor, which needs Vulkan.
- **Video** in a `SurfaceView` goes to a `wl_subsurface` under the toplevel, as on Android.
- **Native GL** (`GLSurfaceView`, SDL2, Unity, libGDX) renders with Mesa straight to a4l's
  `wl_surface`.

**Google Play services** are not part of a4l. A copy of your own runs beside an app that needs it.
Sign-in, device check-in and push messages work; much else does not.

**SMS and phone calls** go through the host's ModemManager, if the user lets the app. They are
tested with the real ModemManager and a pretend modem, not yet with a real one. The sound of a
call is not carried, a call that comes in cannot be answered, and short numbers are refused:
**a4l cannot make emergency calls.**

**Jobs and install sessions.** An app's jobs (`JobScheduler`) run in its own process while it
runs. An app that installs others can stage APKs through `PackageInstaller`: a4l checks the
set (one package, one version, one signer, valid signatures, no other signer or lower version
than what is there) and puts it in `$XDG_DATA_HOME/a4l/packages`, or the directory
`ACL_PACKAGES_DIR` names. Apps that run with the broker then see the package as installed,
and one of them can start it (the installer's "Open"); the app that installed it can uninstall
it, which deletes its data too. `a4l run` does not take a package name yet.

Not there yet: installing from the Play Store, and confinement of an app's native code. An app
that checks its own integrity will usually refuse to start. [`docs/app-corpus-status.md`](docs/app-corpus-status.md) has the
F-Droid corpus app by app, and [`SECURITY.md`](SECURITY.md) says what a4l does and does not
check about an APK.

## Quick start

a4l needs a host ART build from an AOSP tree at the tag in
[`third_party/aosp/METADATA`](third_party/aosp/METADATA):

```sh
source build/envsetup.sh && lunch aosp_x86_64-eng && m dalvikvm dex2oat libart
```

With that and a Wayland session:

```sh
export ACL_AOSP_ROOT=<aosp>          # the build and the tools read the tree from here
meson setup build && meson compile -C build
export ACL_ART_HOME=$ACL_AOSP_ROOT/out/host/linux-x86
ACL_PRESENT_GPU=1 ACL_RUN_TIMEOUT=0 tools/run-apk.sh app.apk --present
```

No path is tried for the AOSP tree that you did not name. With `ACL_AOSP_ROOT` unset the build
still configures: it says so in its summary, leaves out what needs the tree (the stub
`android.jar`, attaching app threads to bionic), and the tests that need it skip.

`ACL_PRESENT_GPU=1` selects the zero-copy path that real apps need. Without it a4l uses `wl_shm`,
and a first run usually looks empty. `tools/run-apk.sh` builds the framework jars on first use
and stops the app after 60 seconds unless `ACL_RUN_TIMEOUT=0`.

On arm64 AOSP has no glibc host ART. The patch set in
[`tools/aosp/glibc-arm64`](tools/aosp/glibc-arm64/README.md) builds one, and the Raspberry Pi
rows above run on it. [`docs/split-process-art.md`](docs/split-process-art.md) describes the
older path that keeps ART in its own bionic process.

## One process, and three paths that never copy a frame

![a4l layer stack: APK, ART, AOSP framework and a4l core in one glibc process](docs/a4l-stack.svg)

Figure 1 draws the boundary the rest of the design follows. Everything inside the dashed
enclosure is one glibc process, on x86-64 and on arm64; everything below it is the stack the
product already ships, unchanged. No Android compositor, no binder driver and no second graphics driver
appear in the drawing because none of them is in the process. On arm64 that takes the glibc host
ART from [`tools/aosp/glibc-arm64`](tools/aosp/glibc-arm64/README.md). With only the stock bionic
host ART, ART runs in a second process ([`docs/split-process-art.md`](docs/split-process-art.md)),
as the note on the sheet says. The accent marks what sits on a zero-copy path.

![a4l present paths: GPU, native GL, video, and the wl_shm fallback](docs/a4l-present-paths.svg)

Figure 2 follows one frame from the app to the display controller on each of the four present
paths. The first three reach the compositor with no CPU copy, and on the native-GL path a4l
allocates no buffer at all -- Mesa renders and commits a4l's own `wl_surface` inside
`eglSwapBuffers`. The fourth is the default, and it is the usual reason a first run without
`ACL_PRESENT_GPU=1` looks empty.

## Questions and reports

Ask in [Discussions](https://github.com/android-4-linux/a4l/discussions). To report how an app
runs, working or not, use the [app report form](https://github.com/android-4-linux/a4l/issues/new/choose).

## Read these first

- [`plan.md`](plan.md) — full design, ADRs, phases, risk register (source of truth).
- [`PROVENANCE.md`](PROVENANCE.md) — **enforced** source/license policy. The overriding rule:
  never open the GPL-3.0 predecessor's tree; take the Android API surface from Apache-2.0 AOSP
  (AOSP-down, not GPL-across).
- [`docs/clean-room.md`](docs/clean-room.md) — the clean-room protocol and current posture.
- [`docs/adr/`](docs/adr/) — architecture decision records.
- [`docs/README.md`](docs/README.md) — an index of everything else under `docs/`.
- [`CONTRIBUTING.md`](CONTRIBUTING.md) — SPDX + provenance + DCO requirements.

## Build

Build system is **Meson** (native to the Wayland/PipeWire/Mesa stack this integrates against).
Heavy vendored deps keep their own builds — **Skia via GN, AOSP ART/frameworks via Soong** — and
are consumed as prebuilt imported artifacts. The unit tests need none of them.

```sh
meson setup build
meson compile -C build
./build/src/shell/a4l           # prints version + linked module roster

meson test -C build                # Tier A unit tests (needs: meson wrap install catch2)
```

Automotive profile is **ON by default**. Build the phone subset (must emit zero automotive
symbols) or cross-compile for a board:

```sh
meson setup build-phone -Dprofile_automotive=false
meson setup build-rk3588 --cross-file cross/rk3588.ini
```

### Packaging

Each optional part has a Meson feature option of its name: `wayland`, `skia`, `vulkan`, `gl`,
`dmabuf_codec`, `gstreamer`, `ffmpeg`, `drm_cxx`, `alsa`, `pipewire`, `libcamera`, `sdbus`,
`secret`, `crypto`. The default, `auto`, builds a part when its dependencies are found;
`enabled` makes a missing dependency a configure error, and `disabled` leaves the part out
whatever is installed. `meson configure build` lists them.

libcamera is used by one file of its own, `<libdir>/a4l/libacl-camera.so`, which a4l loads when an
app asks for a camera. It has to be built for the libcamera of the system it runs on, and can be
packaged apart from a4l. `tools/build-camera-module.sh` builds it alone.

FFmpeg decodes apps' sound and records it. Its structs change with each major version, so a4l is
built for the version installed on the build machine and, with `-Dffmpeg_majors`, for others:

```sh
meson setup build -Dffmpeg_majors=6,7,8,9    # downloads the headers of these releases
```

At run time a4l takes the newest installed version it was built for. Without one, apps get no
compressed sound, and the log says so. `ACL_FFMPEG=61` asks for one by its libavcodec version (60 to
63 are FFmpeg 6 to 9).

`jni.h` is required. It comes from the JDK whose `java` is on `PATH`, and a4l records that
JDK's `javac` and `libjvm.so` paths for `--vm=jvm`. A build with no JDK, or one whose
build machine is not where a4l will run, gives the headers and the paths itself, and can
turn off the search for an AOSP checkout's `android.jar`:

```sh
meson setup build --buildtype=plain \
    -Djni_include=/path/to/jni-headers -Dlibjvm=libjvm.so -Dandroid_jar=none \
    -Dskia=enabled -Dskia_prefix=/path/to/skia -Dvulkan=enabled -Dwayland=enabled
```

Attaching an app's own threads to bionic needs bionic's internal layout, measured from the
AOSP tree the bionic is staged from. By default the build measures it from `$ACL_AOSP_ROOT`
and leaves attach out, without failing, when that is unset or has no tree. A build made apart from that tree takes the layout as a file, and can require it:

```sh
tools/gen-bionic-offsets.sh --require bionic_offsets.h aarch64    # where the AOSP tree is
meson setup build -Dbionic_offsets=/path/to/bionic_offsets.h      # where a4l is built
meson setup build -Dbionic_attach=enabled                         # or: no tree is an error
```

What a4l needs of the AOSP tree to run apps on another machine is staged into one directory:

```sh
tools/stage-runtime.sh --arch aarch64 --out runtime --prefix /usr/lib/a4l \
    --boot-image --webview --cacerts --tar runtime-aarch64.tar.zst
tools/stage-runtime.sh --check runtime      # the same checks, on a directory staged earlier
```

It builds nothing in the tree and first names everything the tree lacks. The directory holds
ART (`art/`), the framework jars and a4l's two (`fw/`), the bionic side (`bionic/`), the fonts
and the CA store Android code reads at `/system` (`system/`), and a `MANIFEST` of what it was
staged from. `--prefix` is where the directory will be on the target; the boot image is built
for the jars at that path. The bionic layout a4l is compiled with is written beside the
directory, for `-Dbionic_offsets`.

An app's own code is compiled for that machine here too, from the profile its APK carries, or it
runs from the JIT there, which compiles while the app is used:

```sh
tools/compile-app.sh app.apk --runtime runtime --location /data/apps/app/base.apk --out staged
```

`--location` is where the APK is on the target; `staged/oat/` goes beside it.

On the target, a4l is given the directory and works out the rest itself:

```sh
a4l run app.apk --runtime=/usr/lib/a4l --present     # or ACL_RUNTIME=/usr/lib/a4l
```

A variable set already (`ACL_ART_HOME`, `ACL_ART_BOOT_IMAGE`, ...) wins over what the directory
gives; `ACL_USE_BOOT_IMAGE=0` runs without the staged boot image.

Android code and native engines read fonts and the CA store at `/system`: without them a
WebView app crashes as Chromium starts, and a native engine (Flutter) draws no text. When the
machine has no `/system/etc/fonts.xml`, a4l gives the app a root of its own with the directory's
`system/` at `/system` and its fonts at `/fonts`, read-only, and everything else as it is. Nothing
changes on the machine. As root it does this in its own process; as another user it needs
unprivileged user namespaces, and runs the app in a child it waits for. `ACL_NO_SYSTEM=1` does
without it, and a4l says at start when there is no `/system` and why.

ART's libraries call zlib by bare names, and the loader gives them the first zlib in the
process, which is the system's: libpng and Mesa brought it in before ART loaded. On arm64 a4l
loads the directory's `libz-host.so` in front of it, since a distribution's there is often
plain zlib with neither the NEON inflate nor the CRC-32 instructions; libpng and Mesa in the
process then use it as well. On x86_64 the system's stays, which on many distributions is
zlib-ng and the faster one. `ACL_ZLIB=runtime` or `ACL_ZLIB=system` says which on either. No
program a4l or the app starts inherits the preload.

The two JNI libraries Soong builds (`libacl_graphics_jni.so`, `libacl_gles_jni.so`) carry a
stamp of their sources, and a4l one of the sources it was built beside. To check a staged
runtime against the a4l it will run with, on any machine:

```sh
a4l check-runtime path/to/libacl_graphics_jni.so path/to/libacl_gles_jni.so   # exit 0: both match
```

`meson install` installs a4l alone: `bin/a4l`, and with FFmpeg
`<libdir>/a4l/libsoundpool.so`, which a4l opens from there itself. Nothing of a subproject
built from a wrap is installed.

## On an ivi-shell compositor

An ivi-shell compositor (Weston's `ivi-shell.so` with a layer-manager controller) shows a
surface only when it has an ivi id that the controller puts on a layer. Give a4l the id:

```sh
a4l run app.apk --present --ivi-surface-id=9000
```

a4l then takes its window role from `ivi_application` and not `xdg_wm_base`, and takes the
size the controller sends as it takes a toplevel's. `ACL_WL_SHELL=ivi` with
`ACL_IVI_SURFACE_ID` does the same. There is no id to ask the compositor for: pick one the
platform has set aside. Run 2026-11-16 on Weston 15 with a test controller, View and GL
apps, single-process and `--split`, and the `wl_shm` presenter on Weston 8 on an SA8155P
board; `wm-ivi-shell` is the test. Not done: `ivi_wm` (a4l does not place or raise its own
surface), and input was not tried.

The controller says where the surface goes only once it has placed it. Until then a4l sizes
its window, and the display its app sees, from the first output the compositor lists, and
resizes when the controller's size arrives. On a machine with more than one screen that
first output may not be the one the surface is placed on: on the SA8155P it is the wider of
two, so an app starts at 1920x720 and is resized to the 1280x720 screen. Set the size to
start at:

```sh
ACL_DISPLAY_SIZE=1280x720 a4l run app.apk --present --ivi-surface-id=9000
```

`ACL_DISPLAY_SIZE=<width>x<height>`, in pixels, replaces the output's size everywhere: the
app's display metrics and configuration, and the window's first size. It works under any
shell. The scale, and so the density, still come from that first output.

## Layout

```
src/{runtime,pkg,wm,gfx,input,audio,media,svc,ndk,shell}   native core (C++23)
src/svc/car/                                                vehicle property hub (automotive)
hosts/{cal,media}                                           Car App Library + media bridges (automotive)
third_party/{aosp,skia}                                     vendored, pinned, prebuilt-consumed
specs/                                                      sanitized functional specs (clean-room)
tests/{unit,integration,cts-runner,app-corpus}             Tier A/B + CTS oracle + real-app corpus
docs/adr/                                                   architecture decision records
scripts/, .github/workflows/                                CI license/provenance/SPDX gates (Gate G0)
```

## License

Apache-2.0. Copyright 2026 Contributors to a4l, stated in [`NOTICE`](NOTICE).

[`LICENSE`](LICENSE) holds the license text verbatim, because automated license
detection matches that file by content rather than by what it claims; [`LICENSES/`](LICENSES/)
holds the same text under its SPDX identifier, where the [REUSE](https://reuse.software)
specification looks for it. Every file in the tree declares its own license with an SPDX
tag, `REUSE.toml` records the copyright holder for files that cannot carry a header, and
`reuse lint` verifies that nothing is unaccounted for.
