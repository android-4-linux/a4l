# SPDX-License-Identifier: Apache-2.0
# Provenance: plan.md §2, ADR-4, Addendum A02. No GPL-3.0 sources.
#
# gfx/ — Skia-backed Canvas/Surface/Paint/Bitmap JNI (skia-shm/egl/vulkan-dmabuf
# via wcs canvases), text stack (Skia + HarfBuzz/ICU/fontconfig; minikin fallback).
# Single pinned Skia shared with wcs (no ODR duplication) — see A02.2. When a pinned
# Skia prefix is present (have_skia), the real raster backend (gfx_skia.cpp) is
# compiled in and linked against it; otherwise gfx is the self-contained software
# rasterizer only.
gfx_sources = [files('gfx.cpp')]
# NV12/P010 -> XBGR8888 for a compositor that does not take the decoder's format. Built
# everywhere: without GL it is a converter that cannot be created.
gfx_sources += files('video_convert.cpp')
gfx_deps = []
if have_skia
  gfx_sources += files('gfx_skia.cpp')
  gfx_deps += skia_dep
endif
# The Ganesh Vulkan present target (P2.4/V1) — pinned Skia's Vulkan backend rendering
# into a GPU SkSurface (dma-buf export lands in V2). Needs system vulkan + libdrm.
if have_vulkan
  gfx_sources += files('gfx_vk.cpp')
  gfx_deps += [vulkan_dep, libdrm_dep]
endif
# The host GL device (GLSurfaceView Stage 1): gbm-backed headless GLES rendering into a
# dma-buf, presented via the same zwp_linux_dmabuf_v1 path as the Vulkan frame. Needs
# EGL + GLESv2 + gbm + libdrm (drm_fourcc.h). gl_egl.h includes gfx_vk.h for DmabufFrame,
# so this is compiled independently of have_vulkan.
if have_gl
  gfx_sources += files('gl_egl.cpp')
  # An EGL window on the toplevel that a rendered dma-buf frame is drawn to: the present
  # path for a vendor EGL whose window buffers linux-dmabuf cannot describe.
  gfx_sources += files('egl_blit.cpp')
  # HardwareBuffer: a gbm_bo exported as a dma-buf (gfx::DmabufFrame) — the zero-copy graphics
  # buffer under Flutter's external-texture path and android.hardware.HardwareBuffer.
  gfx_sources += files('hardware_buffer.cpp')
  # SwFramePool: NV12 dma-bufs a software video decoder's frames are copied into.
  gfx_sources += files('sw_frame_pool.cpp')
  # AHardwareBuffer representation + the EGL_NATIVE_BUFFER_ANDROID -> EGL_LINUX_DMA_BUF_EXT
  # translation the engine's texture import needs (M2).
  gfx_sources += files('ahardware_buffer.cpp')
  # A SurfaceTexture's frame bound to the app's own external texture (updateTexImage).
  gfx_sources += files('surface_texture_gl.cpp')
  # BufferQueue: the dma-buf pool under a4l's real android.media.ImageReader (M3c).
  gfx_sources += files('buffer_queue.cpp')
  gfx_deps += [egl_dep, glesv2_dep, gbm_dep, gl_libdrm_dep, wl_egl_dep]
  # GLSurfaceView Stage 2a: the com.google.android.gles_jni.EGLImpl natives (EGL10 on host
  # libEGL). Needs JNI headers; compiled only when the JVM/JNI is present.
  if have_jni
    gfx_sources += files('egl10_jni.cpp')
    # android.opengl.EGL14 natives (media3/ExoPlayer PlaceholderSurface + direct EGL14 users).
    gfx_sources += files('egl14_jni.cpp', 'egl15_jni.cpp')
    gfx_deps += jni_dep
  endif
endif
gfx_lib = static_library(
  'acl_gfx',
  gfx_sources,
  include_directories : [config_inc, core_inc],
  dependencies : gfx_deps,
)
# Propagate Skia's link args to whoever links acl_gfx (the archives resolve at final
# link, not in the static lib).
gfx_dep = declare_dependency(
  link_with : gfx_lib,
  dependencies : gfx_deps,
)
module_libs += gfx_lib

# Dev tool + M1 proof for the Flutter external-texture bridge: allocate a HardwareBuffer, CPU-fill a
# pattern, import its dma-buf as an EGLImage, sample it via GL_TEXTURE_EXTERNAL_OES, and read back
# bit-exact. Headless (surfaceless EGL on a render node). Built only when the GL backend is present.
if have_gl
  executable(
    'acl-hwbuf-probe',
    files('hwbuf_probe_main.cpp'),
    include_directories : [config_inc, core_inc],
    link_with : [gfx_lib, acl_log],
    dependencies : [fmt_dep, egl_dep, glesv2_dep, gbm_dep, gl_libdrm_dep],
    install : false,
    build_rpath : a4l_lib_rpath,
  )
endif
