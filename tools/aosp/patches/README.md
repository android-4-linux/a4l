<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Provenance: a4l P2.4/S4a build tooling; patches external/skia (Apache-2.0/BSD). No GPL-3.0 sources. -->

# AOSP-tree patches for a4l

Changes to the vendored AOSP tree (`$ACL_AOSP_ROOT`, pinned
android-13.0.0_r84) that a4l's host build needs. Kept here so the build is reproducible and the
modifications are reviewable (clean-room provenance). Apply into the AOSP checkout, then rebuild.

## `external-skia-host-vulkan.patch` (P2.4/S4a)

Enables the **Ganesh Vulkan and OpenGL ES** backends in Android's **host** `libskia` (`linux_glibc`). By default
the host Skia is CPU-only — `linux/include/config/SkUserConfig.h` sets `SK_SUPPORT_GPU 0`, and the
entire GPU/Vulkan source set + `SK_VULKAN`/`SK_USE_VMA` are gated to `target: { android }` in
`external/skia/Android.bp` (layoutlib never needed GPU). This patch:

- `linux/include/config/SkUserConfig.h`: `SK_SUPPORT_GPU 1` + define `SK_VULKAN` + `SK_USE_VMA` +
  `SK_GL`.
- `Android.bp`: add the GPU source set (~315 `src/gpu/*`, `src/image/*Gpu*`, `src/sksl/codegen/*`,
  the `GrVulkanMemoryAllocator`) to the `libskia` **`host_linux`** target block, with the GL backend
  but not its EGL glue (`src/gpu/gl/egl/*`), plus the vendored Vulkan headers on the include path. Same for `skia_arch_defaults`' VMA.

Skia calls Vulkan through consumer-provided function pointers (`GrVkGetProc` on `GrVkBackendContext`),
so `libskia` links **no** Vulkan loader — a4l supplies the entrypoints. OpenGL ES is the same: a4l
hands Skia a `GrGLInterface` assembled from its own lookup. After applying:

```sh
cd $ACL_AOSP_ROOT && git -C external/skia apply <this patch>   # or patch -p1
lunch aosp_x86_64-eng
m out/soong/.intermediates/external/skia/libskia/linux_glibc_x86_64_static/libskia.a
# verify: nm -C .../libskia.a | grep 'GrDirectContext::MakeVulkan'   (578 GrVk* symbols)
```

**Why:** S4a GPU-native zero-copy — Android's Skia (the same Skia the `android.graphics` natives use)
renders `Canvas` draws straight into a4l's dma-buf `VkImage` via Ganesh Vulkan, over a `VkDevice`
shared with a4l's gfx, removing the S3b CPU upload. Only `libacl_graphics_jni` needs rebuilding
against the Vulkan-enabled `libskia`; other host tools keep their prebuilt CPU `libskia` unless
rebuilt. The CPU-render path (S3b) is unaffected.

## `chromium-webview-vulkan-functor.patch` (WebView hardware present)

Applies to a **Chromium** checkout (its `src/`, the `system_webview_apk` build), not
AOSP. Lets Chromium's WebView `AwDrawFn` **Vulkan functor** composite directly into a4l's
Ganesh-Vulkan present frame (direct mode: viz + functor share a4l's `VkDevice`, no AHardwareBuffer
round-trip). Ten changes across the render, GPU-raster, shared-image, and shared-memory paths:

- `aw_draw_fn_impl.cc` — `CreateDrawContext` derives the `SkColorType` from `params->format` instead
  of hardcoded `MakeN32Premul` (a4l's present target is **BGRA**, the Wayland/DRM-native byte order;
  N32 resolves to RGBA on this build, which fails `GrVkSecondaryCBDrawContext::Make`'s
  colortype↔format check). `DrawVk` gains `ScopedAllowBaseSyncPrimitives/BlockingForTesting` — a4l
  calls the functor from its own present thread (its hwui-RenderThread equivalent), and the direct
  path blocks on the Viz thread (`ScheduleOnVizAndBlock`), which Android only permits on RenderThread.
- `aw_vulkan_context_provider.cc` — `ScopedAllowBlockingForTesting` around InitVk's libvulkan load.
- `gpu/vulkan/android/vulkan_implementation_android.cc` — the WSI surface extensions
  (`VK_KHR_surface`/`VK_KHR_android_surface`) become optional (required only when `using_surface`);
  a4l renders offscreen and host Mesa exposes no Android WSI. Pair with `--disable-vulkan-surface`.
- `third_party/ashmem/ashmem-dev.c` — memfd-backed `ASharedMemory` (host has no `/dev/ashmem`).
- `gpu/command_buffer/service/shared_image/external_vk_image_backing_factory.cc` — `IsSupported`/
  `CreateSharedImage` allow **cross-thread** (`thread_safe`) images. On host Mesa the AHardwareBuffer
  factory is unavailable, so `ExternalVkImageBacking` is the *only* Vulkan backing — and WebView's
  GPU-raster tiles are cross-thread (rastered on a worker, read by the display compositor). The
  upstream rejection left tile content with no factory, so map tiles / page content never composited
  while solid backgrounds did. The backing already syncs GPU access with `VkSemaphore`s across
  Begin/EndAccess, covering the produce-then-consume tile pattern.
- `gpu/command_buffer/service/shared_image/external_vk_image_backing.cc` — `ProduceSkia` relaxes the
  `DCHECK_EQ(context_state_, context_state)`. With the display compositor on a4l's separate
  RenderThread, raster and display use two `SharedContextState`s on the **same** a4l `VkDevice`, so a
  tile backing created on the raster context is produced for the display context here — a mismatch the
  DCHECK never anticipated. The representation reads via the backing's own `context_state_` and the
  `VkImage` is device-level shareable, so it is safe. (Pairs with the factory change above; together
  they are what make tile pixels reach the composite.)
- `gpu/command_buffer/service/shared_image/external_vk_image_backing.cc` — two more changes, for
  what a page writes through GL: video frames, a 2D canvas, WebGL. `UseSeparateGLTexture` returns
  true, so such an image has a GL texture of its own instead of one that aliases the `VkImage`'s
  memory. Aliasing needs GL and Vulkan synchronized through an external semaphore, and on host Mesa
  the export of that semaphore (`vkGetSemaphoreFdKHR`, `SYNC_FD`) did not return: the GPU thread
  stayed in `drmSyncobjTimelineWait`, a video's frames were never uploaded, and
  `getContext('webgl')` hung the page. And `EndAccess` copies the GL texture to the `VkImage` when
  a GL write ends, on the GPU thread. Upstream copies at the next Vulkan read, which under a4l is
  the display compositor's on a4l's render thread, where that GL context cannot be made current.
  The copy is a `glReadPixels` per written frame.
- `gpu/vulkan/android/vulkan_implementation_android.cc` and
  `gpu/command_buffer/service/shared_image/android_video_image_backing.cc` — an RGBA video frame has
  no YCbCr conversion. Chromium takes a `MediaCodec` frame from an NDK `AImageReader` as an
  `AHardwareBuffer` and assumes it is YUV with an external format, as on every Android device. a4l
  converts a decoder's picture to RGBA on the GPU before the reader has it, and its Vulkan forwarder
  reports `VK_FORMAT_R8G8B8A8_UNORM` for the buffer. `GetSamplerYcbcrConversionInfo` passes that
  format on and `GetYcbcrInfo` then returns no info, so the display compositor asks Skia for a plain
  RGBA texture. Without this every frame logged `Failed to create the promise sk image`.
(An earlier `cc/trees/presentation_time_callback_buffer.cc` bound-workaround was **removed**: it
guarded a `DCHECK_LE(size, kMaxBufferSize)` FATAL from a buffer that grew unbounded when the WebView
was not swapping — a symptom of the pre-`on_sync` render path. With the `on_sync` frame-pull wired,
the output device swaps and `PopPendingCallbacks` drains the buffer normally — measured peak size 4
over 840 frames — so the workaround is no longer needed.)

The two backing changes above assume one `VkDevice`. Chromium's GPU thread makes a device of its
own (`VulkanInProcessContextProvider`), so a4l's Vulkan forwarder (`src/ndk/bionic_runtime.cpp`)
answers that thread's `vkCreateDevice` with a4l's device, and holds a4l's queue lock around its
`vkQueueSubmit` and `vkQueueWaitIdle`. With two devices V3DV failed the submits (`MESA: error: Draw
call returned ...`) and the presenter stopped. The swapchain functions Chromium looks up and never
calls are stubs when a4l's device has no swapchain.

Video: H.264 has one decoder in an Android build, `MediaCodec`, whatever
`--disable-accelerated-video-decode` says. With Vulkan Chromium takes its frames from an
`AImageReader` (a4l's `libmediandk.so`) and imports each `AHardwareBuffer` with
`VK_ANDROID_external_memory_android_hardware_buffer`, which the forwarder answers with a dma-buf
import. A build without `proprietary_codecs` plays no H.264 or AAC at all ("the format is not
supported").

Build (`out/webview-arm64/args.gn`; `target_cpu = "x64"` for the x86 one):

```
target_os = "android"
target_cpu = "arm64"
is_debug = false
is_component_build = false
dcheck_always_on = false
symbol_level = 1
treat_warnings_as_errors = false
fatal_linker_warnings = false
proprietary_codecs = true
ffmpeg_branding = "Chrome"
```

then `third_party/ninja/ninja -C out/webview-arm64 system_webview_apk`. Chromium 109's build
scripts want Python 3.8: put depot_tools' own (`third_party/depot_tools/.cipd_bin/3.8/bin`) first
on `PATH` as `python3` and `python`. With gperf 3.2 on the host, put a `gperf` wrapper there too
that drops the fallthrough block gperf 3.2 writes (the `#if (defined __cplusplus ...` to `#endif`
lines): Chromium's `gperf.py` adds `[[fallthrough]]` itself and two in a row do not compile. The
APK is `out/webview-arm64/apks/SystemWebView.apk`.

Runtime (see `tools/run-apk.sh`): `ACL_WEBVIEW_VULKAN=1` auto-adds `--webview-draw-functor-uses-vulkan
--disable-vulkan-surface --disable-accelerated-video-decode` (video is decoded in software; set
`ACL_WEBVIEW_HW_VIDEO=1` to leave MediaCodec decode on). On a multi-ICD host, pin the loader to the GPU's ICD via
`VK_DRIVER_FILES=/usr/share/vulkan/icd.d/radeon_icd.x86_64.json` (a non-matching ICD can crash
`vkCreateInstance`).

## `chromium-webview-present-feedback.patch` (WebView presentation timing)

Applies to the **Chromium** checkout, alongside `chromium-webview-vulkan-functor.patch`. Feeds a4l's
real `wp_presentation` feedback into WebView's presentation feedback so its frame pacing /
presentation-time callbacks see true vsync timing instead of the draw-time `TimeTicks::Now()` + a
**zero interval** the Viz output device reports. One change:

- `components/viz/service/display_embedder/skia_output_device.cc` — `SwapInfo::CallFeedback` resolves
  `acl_webview_get_present_timing` from `libwebviewchromium_plat_support.so`
  (`dlopen(RTLD_NOLOAD)` + `dlsym` — `RTLD_DEFAULT` does not reach it in a4l's bionic namespace) and,
  when it returns a non-zero present time, reports `PresentationFeedback(present_ns, refresh_ns,
  flags)` instead of the draw-time fallback.

a4l side (present path): `dmabuf_presenter` exposes the last `wp_presentation` feedback via
`IPresenter::last_present_feedback` (CLOCK_MONOTONIC only — matches `base::TimeTicks`); `jvm_vm`
samples it on the present thread and, on the RenderThread before the functor draw, pushes it through
`webview_functor_vk` → `acl_libwebviewchromium_plat_support.so` (`acl_webview_functor_set_present_timing`
→ atomics read by the getter above). **Opt-in via `ACL_PRESENT_FEEDBACK`** — the gate is a4l-side only
(Chromium's bionic `getenv` does not see a4l-injected env vars; the getter returning 0 when the feature
is off is what keeps Chromium on its draw-time fallback). Confirmed end-to-end: Chromium reads a4l's
real timestamp + a ~4.167 ms (240 Hz) interval.

## `libcore-host-musl-sigrtmin.patch` (musl host ART)

On a **musl** host, `libjavacore`'s async-close monitor picks a signal musl refuses to let anyone
handle, so the handler is never installed and the signal it later sends has no handler to catch it.
`luni/src/main/native/AsynchronousCloseMonitor.cpp` selects the signal at compile time:

```c
#if defined(__Fuchsia__)
static const int BLOCKED_THREAD_SIGNAL = SIGRTMIN + 2;     // dynamic: 37 on musl
#else
static const int BLOCKED_THREAD_SIGNAL = __SIGRTMIN + 2;   // raw: 34
#endif
```

`__SIGRTMIN` is not a musl symbol — AOSP's own overlay supplies it
(`external/musl/android/include/signal.h:33`, `#define __SIGRTMIN 32`), so the `#else` branch
compiles and resolves to **34**. musl reserves 32/33/34 for its own use (`SIGTIMER`/`SIGCANCEL`/
`SIGSYNCCALL`, `src/internal/pthread_impl.h:129-131`) and rejects all three outright:
`src/signal/sigaction.c:64` is `if (sig-32U < 3 || …) { errno = EINVAL; }`. Its public `SIGRTMIN`
is `__libc_current_sigrtmin()`, a function returning **35** (`src/signal/sigrtmin.c`), so the
Fuchsia branch lands clear of the reservation.

The patch adds `ANDROID_HOST_MUSL` to that first branch. The macro is a Soong musl-toolchain define
(`build/soong/cc/config/x86_linux_host.go:48`, in `linuxMuslCflags`), and it reaches **both** musl
hosts: the shipped `linux_musl_x86_64` and B2's `linux_musl_arm64`, because `toolchainMusl.Cflags()`
returns `${config.LinuxMuslCflags}` and B2's arm64 factory composes that mixin
(`tools/aosp/b2-musl-arm64/arm64_musl_host.go:47`). One file, one `#if`, no behavior change on
glibc or bionic hosts.

**Failure shape, unpatched.** `init()` logs and continues — `sigaction` returning -1 only produces
`ALOGE("setting blocked thread signal handler failed: …")` (line 88), so startup looks healthy.
The damage appears later: `signalBlockedThreads()` calls `pthread_kill(thread, 34)` whenever one
thread closes an fd another is blocked on, and musl's `pthread_kill` passes the signal straight to
`tkill` with no reservation check (`src/thread/pthread_kill.c`). With no handler installed, the
default disposition of a realtime signal terminates the process. **This chain is traced from the
musl and libcore sources, not observed under a debugger** — what is directly confirmed is the
`sigaction` rejection and the absent handler.

Apply into the AOSP checkout:

```sh
git -C $ACL_AOSP_ROOT/libcore apply .../libcore-host-musl-sigrtmin.patch
```

Pinned against `libcore` at `android-13.0.0_r84` (`df86e79006a`). See
`tools/aosp/b2-musl-arm64/README.md` for the musl host ART bring-up this belongs to.

## `art-x86_64-class-root.patch` (x86_64 boot images)

Without it, apps on x86_64 crash now and then inside Java's own atomic arrays.

`CodeGeneratorX86_64::LoadClassRootForIntrinsic` records where a class's address goes in a boot
image, and does not emit the instruction that holds it. dex2oat then writes the address over the
instruction before, in VarHandle code the jump back from a read barrier. The jump goes into the
image's data.

The read barrier runs only during a garbage collection, so the crash comes and goes: SIGSEGV
with `rip` in `boot-core-libart.art`, in a method such as `AtomicIntegerArray.compareAndSet`.
Instagram and Facebook met it on their first screens. A boot image of a4l's has 72 such jumps
without the patch and none with it.

The patch adds the instruction, as the functions beside it have it. arm64 and the JIT are not
affected.

ART has the fix from `android17-release` on. The release branches from `android13-release` to
`android16-qpr2-release` do not, so the patch is needed for as long as a4l builds against one of
those. (The public `main` branch stopped in March 2025 and does not have it either; it was
reported upstream as [issue 598258276](https://issuetracker.google.com/issues/598258276) from
that reading, before the Android 17 branches were checked.)

```sh
git -C $ACL_AOSP_ROOT/art apply .../art-x86_64-class-root.patch
lunch aosp_x86_64-eng && m dex2oat libart-compiler
```

`run-apk.sh` then builds the boot image again; a staged runtime has to be staged again.
`tools/check-boot-image.py` looks for the jumps, and both warn where they find one. Against `art`
at `android-13.0.0_r84` (`aeeafbd45929`).

## `art-arm64-null-base.patch` (null reads on arm64)

Without it, an arm64 app that reads a field of null while the garbage collector runs can end with
SIGSEGV where it should get a `NullPointerException`.

While the collector marks, compiled code loads a reference field through a thunk. For a null
holder the thunk went back to the load after adding the top half of `ip0` to the base, and `ip0`
had not been loaded. With 39-bit user addresses the sum stays in the null page. With 48 bits it
does not. The patch branches past the addition.

```sh
git -C $ACL_AOSP_ROOT/art apply .../art-arm64-null-base.patch
```

Three compilers hold the code, and each has to be built with the patch in the tree:

| File | Compiles |
|---|---|
| `dex2oat64`, x86-64 (`m dex2oat libart-compiler`) | the arm64 boot image, in `stage-runtime.sh` |
| `dex2oats`, `linux_bionic_arm64` | an app at install, on the target |
| `libart-compiler.so`, `linux_glibc_arm64_shared` | the JIT's code, on the target |

Then stage the runtime again, and compile the installed apps again.

`NullDuringGc.java` reads a field of null while the collector runs. It needs a kernel with 48-bit
user addresses; with 39 bits it passes either way. On an RK3588 board (2027-01-01, two 6 s runs of
each, compiled by `dex2oat64` and without the JIT) the stock compiler's code ended with SIGSEGV at
`0x10007`, and with the patched one's 436,000 and 428,000 reads threw. The JIT gives the same. A
staged arm64 boot image had 1371 such thunks without the patch and has none with it.
Against `art` at `android-13.0.0_r84` (`aeeafbd45929`).

## `external-zlib-chunk-inflate.patch` (faster inflate)

With it `java.util.zip.Inflater` is about a quarter faster on arm64: 140 to 152 MB/s where
AOSP's build gives 111 to 124, on one Cortex-A72 of a PinePhone Pro with a 64 KB buffer. An APK's
entries, an app's unpack at first start and every gzip stream go through it.

That is ART's `libz-host.so`, and in an a4l process ART's libraries reach it only when a4l
loads it in front of the system's zlib, which it does on arm64 (`ACL_ZLIB`, in the README's
runtime section). Until it did, the numbers above held for `dalvikvm` alone.

The zlib in AOSP is Chromium's, and its build leaves Chromium's chunk inflate
(`contrib/optimizations`) off, with a note that `DeflaterTest` fails. It does: 5 of 24 cases. The
chunk inflate copies in 16-byte pieces and, as it returns, fills up to 16 bytes after the output
with `0x55`. All of that is inside the buffer it was given, which zlib's interface allows.
`Inflater.inflate(b, off, len)` hands zlib a pointer into the app's array and promises that only
the bytes it returns are written, so an app that inflates into part of a larger array would have
the bytes after its data overwritten.

The patch turns the chunk inflate on for arm64 (NEON) and x86 (SSE2) and adds
`a4l_inflate_safe.c`, which is `inflate()` in front of it: the chunk inflate runs into a scratch
buffer, one a thread and at most 256 KB, and only the bytes produced are copied to the caller.
The copy costs 2 to 4% of what the chunk inflate gains. `DeflaterTest` then passes, 24 of 24:
on x86_64 and on arm64, with the libraries Soong builds.
`tests/integration/run_inflate_bounds_test.py` checks the same promise from an app.

An app's native code gets it too, through bionic's `libz.so`: 109 to 110 MB/s on the PinePhone
Pro where the build without the patch gives 91 to 93, for `uncompress` of 3 MB of text-like
data. zlib does not promise a native caller that the space after the bytes produced is left
alone; with the scratch buffer it is, and the `native-inflate` case of `ndk-calls` checks
that along with the bytes and both ends of the buffer.

`a4l_inflate_safe.c` also has zlib look at the processor when the library loads. Chromium's
`crc32()` and `adler32()` take the CRC-32, carry-less multiply and NEON code only after
`cpu_check_features()` has run, and only `deflateInit` and `crc32(0, NULL, 0)` run it.
`java.util.zip.CRC32` calls neither, so an app that checks a data file and has compressed
nothing got the table code: 588 MB/s on a Cortex-A72 that does 9573. The x86_64 host build has
no such code (`CPU_NO_SIMD`) and is not changed by this.

On the PinePhone Pro, an app whose first start checks and unpacks a 1.9 GB data file of
20841 entries (Java, one thread) took 34 to 44 s to check and 77 to 84 s to unpack with the
runtime's zlib, and 49 to 52 s and 89 to 92 s with Manjaro's zlib 1.3.1: four starts of each,
by the app's own count. The check alone on one Cortex-A72, outside the app: 45.8 s with the
system's zlib, 39.6 s with the runtime's before it looked at the processor, 34.5 s after.

Every caller of that zlib gets the scratch buffer, the C++ ones too (`libziparchive`), which do
not need it. 32-bit arm is left as AOSP has it.

```sh
git -C $ACL_AOSP_ROOT/external/zlib apply .../external-zlib-chunk-inflate.patch
lunch aosp_x86_64-eng && m libz
```

`m libz` builds the x86_64 pair. The arm64 pair is built by output path, on the same lunch
target: ART's library as `tools/aosp/glibc-arm64/README.md` builds the others, and bionic's
with the cross host the tree has of its own:

```sh
HOST_CROSS_OS=linux_bionic HOST_CROSS_ARCH=arm64 ALLOW_MISSING_DEPENDENCIES=true \
  m --skip-soong-tests --soong-only \
  out/soong/.intermediates/external/zlib/libz/linux_bionic_arm64_shared/libz-host.so
```

A staged runtime has to be staged again: `libz-host.so` for ART, and bionic's `libz.so` for an
app's native code. Against `external/zlib` at `android-13.0.0_r84` (`31f89f2cca24`).
