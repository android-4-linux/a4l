# Meson subprojects

Meson `.wrap` files declaring how dependencies are located or fetched. Wraps are tracked;
the checked-out sources they produce are gitignored (see `/.gitignore`).

## Two classes of dependency

**System / small deps** — resolved via `dependency()` with a wrap fallback (e.g. Catch2).
Fetched from Meson WrapDB by `meson wrap install <name>` or on first `meson setup`.

**Heavy vendored deps (Skia, AOSP ART/frameworks)** — NOT built by Meson. They keep their
own build systems (Skia = GN, AOSP = Soong) and are consumed as **prebuilt imported
artifacts**. When `gfx/` lands, Skia is wired in via a `gfx/FindSkia`-style helper (or a
`.wrap` pointing at the prebuilt tree once its location is fixed); the authoritative
origin/tag/SHA/license lives in `third_party/skia/METADATA`. No placeholder `.wrap` is
committed for it, because Meson parses every `.wrap` in this directory eagerly and a
sectionless stub fails configuration. The single-pinned-Skia rule (A02.2) is recorded in
`third_party/skia/METADATA`.

## Dependencies
- **Catch2** (`catch2.wrap`, Tier A unit tests, BSL-1.0) — pinned WrapDB wrap (v3.14.0),
  fetched on first `meson setup`. The test target is `required: false`, so an offline setup
  that cannot fetch it disables the tests with a warning rather than failing. Refresh with
  `meson wrap update catch2`.
- **wayland-cxx-scanner** (`wayland-cxx-scanner.wrap`, wm/ Wayland bindings, MIT) — pinned
  `wrap-git` at tag **v1.0.1**. Only reached when neither `-Dwcs_root=` nor a
  `../wayland-cxx-scanner` sibling checkout resolves, so a wcs developer keeps editing their
  own checkout and everyone else gets the pin. `subproject()` is `required : false`: an
  offline setup disables the real presenter rather than failing. Bump the `revision`
  deliberately — it is never a branch.
- **pugixml** (`pugixml.wrap`, BSD-2-Clause) — wcs's XML parser, not a4l's. Meson resolves a
  nested subproject's wrap from the **top-level** project, so the wrap has to live here for
  the wcs subproject to build on a machine without a system pugixml. Pinned WrapDB wrap
  (v1.15); refresh with `meson wrap update pugixml`.
- **drm-cxx** (`drm-cxx.wrap`, KMS scanout present sink, MIT) — resolved via
  `dependency('drm-cxx', fallback : ...)`, `required : false`. Normally a local sibling
  checkout symlinked in as `subprojects/drm-cxx` (gitignored); the wrap points at the git
  remote for a clean checkout.
- **dmabuf-codec** (`dmabuf-codec.wrap`, hardware video decode engines, MIT) — resolved via
  `dependency('dmabuf-codec', fallback : ...)`, `required : false`. Pinned `wrap-git` at a
  commit. It links nothing of the device's: the OpenMAX core and libva are loaded at run
  time, and V4L2 is the kernel's API. Without it video decodes through GStreamer or FFmpeg.
  For local development symlink a sibling checkout in as `subprojects/dmabuf-codec`.
- **sdbus-c++** (`sdbus-c++.wrap`, every D-Bus backend, LGPL-2.1-only with its header
  exception) — pinned `wrap-file` at **v2.2.1**, built by a4l's own
  `packagefiles/sdbus-c++/meson.build` as a shared library, so a4l still links it dynamically.
  Reached only when the system has no sdbus-c++ 2.x (Ubuntu 24.04's is 1.x; boards have none).
  `-Dsdbus_libsystemd_api=244` builds it for an older libsystemd than the sysroot's: sdbus-c++
  leaves out the calls newer than that version, and the `sdbus-boundary` test checks the
  library's symbol versions. `tools/stage-a4l-libs.sh` ships it beside a4l with its license and
  a note of where its source is.
- **Skia** — not a Meson subproject; consumed as a prebuilt (A02.2). `-Dskia_prefix=`, else
  `$ACL_SKIA_PREFIX` and the conventional install locations are searched. Build one with
  wcs's `scripts/build-skia.sh` at the shared pin. See `third_party/skia/METADATA`.
