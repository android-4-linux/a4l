// SPDX-License-Identifier: Apache-2.0
// Provenance: Khronos EGL 1.0 spec + EGL/egl.h; the JNI contract of AOSP's
// com.google.android.gles_jni.EGLImpl (frameworks/base/opengl/java + core/jni,
// behavioral — method set, EGL*Impl wrapper-object handle model). Re-authored,
// not copied. No GPL-3.0 sources.
//
// GLSurfaceView Stage 2a: a4l's com.google.android.gles_jni.EGLImpl natives —
// the EGL10 the app's GLThread drives. Almost all methods pass through to host
// Mesa libEGL on the EGLDisplay a4l hands out; only two need acl:
// _eglGetDisplay (a4l's wl_display-bound display) and _eglCreateWindowSurface
// (android.view.Surface -> a wl_egl_window on a4l's wl_surface). The runtime
// supplies both via AclEgl10Hooks so this stays free of gfx::GlDevice / Surface
// details. Compiled when ACL_HAVE_GL (needs libEGL) and JNI headers are
// present.

#ifndef ACL_GFX_EGL10_JNI_H
#define ACL_GFX_EGL10_JNI_H

#include "acl_config.h"

#if ACL_HAVE_GL

#include <EGL/egl.h>
#include <jni.h>

namespace acl::gfx {

// The two runtime-provided seams the EGL10 natives can't answer on their own.
struct AclEgl10Hooks {
  // eglGetDisplay(EGL_DEFAULT_DISPLAY): the EGLDisplay the app should use —
  // a4l's wl_display-bound display (so a later wl_egl_window shares that
  // connection), NOT Mesa's default. Returns EGL_NO_DISPLAY if the GL device
  // isn't up.
  EGLDisplay (*get_display)(void* user) = nullptr;
  // _eglCreateWindowSurface(display, config, android.view.Surface, attribs):
  // resolve the Surface to a4l's wl_surface, make a wl_egl_window + EGLSurface.
  // EGL_NO_SURFACE on failure. `attribs` is an EGL_NONE-terminated list or
  // nullptr.
  EGLSurface (*create_window_surface)(JNIEnv* env,
                                      jobject surface,
                                      EGLConfig config,
                                      const EGLint* attribs,
                                      void* user) = nullptr;
  // _eglCreateWindowSurfaceTexture(display, config,
  // android.graphics.SurfaceTexture, attribs): the producer end of a
  // TextureView's SurfaceTexture. Back it with an OFFSCREEN, dma-buf-exporting
  // GL window (gbm), so the app's GLThread renders + swaps into a buffer a4l
  // owns — instead of a wl_surface (a TextureView is composited into the view
  // tree, not a subsurface). The produced frame is routed to the SurfaceTexture
  // consumer for the TextureLayer to draw. EGL_NO_SURFACE on failure. `attribs`
  // is an EGL_NONE-terminated list or nullptr.
  EGLSurface (*create_surfacetexture_surface)(JNIEnv* env,
                                              jobject surface_texture,
                                              EGLConfig config,
                                              const EGLint* attribs,
                                              void* user) = nullptr;
  // eglSwapBuffers(surface): if `surface` is a SurfaceTexture producer window
  // (from create_surfacetexture_surface), read the just-rendered frame back and
  // route it to the SurfaceTexture consumer, then swap — return true (handled).
  // Return false for any other surface so the caller does an ordinary
  // eglSwapBuffers.
  bool (*swap_surfacetexture)(void* egl_surface, void* user) = nullptr;
  // Is `egl_surface` a SurfaceTexture producer window? eglMakeCurrent uses it
  // to route the bind to the native-GL donor %fs (mixed Java-EGL/native-GL
  // context bridging).
  bool (*is_surfacetexture_surface)(void* egl_surface, void* user) = nullptr;
  // An offscreen surface of `width` x `height` for `config` of `display`, a
  // display that has no pbuffer configs: Mesa's gbm platform, which the display
  // is on whenever a4l renders to dma-bufs, offers window configs only. With
  // this set, eglChooseConfig answers a request for a pbuffer config that
  // matched nothing with a window config, and eglCreatePbufferSurface on a
  // config that cannot make a pbuffer comes here. EGL_NO_SURFACE on failure.
  EGLSurface (*create_offscreen_surface)(EGLDisplay display,
                                         EGLConfig config,
                                         int width,
                                         int height,
                                         void* user) = nullptr;
  // The app is destroying `egl_surface` with eglDestroySurface, which runs
  // next. A window a4l made for the app gives the handle up here (see
  // GlWindow::surrender_egl_surface).
  void (*surface_destroyed)(void* egl_surface, void* user) = nullptr;
  // The display an app's window surface can be made on, without waiting for
  // one: the GL present session's when it is up, or the fallback device's
  // when the app has a GL view on the plane under its view tree.
  // EGL_NO_DISPLAY when the app has neither. android.opengl.EGL14 asks this
  // for EGL_DEFAULT_DISPLAY; it is used offscreen too, by code that must not
  // be held up or moved to a4l's device when there is no window to draw.
  EGLDisplay (*peek_display)(void* user) = nullptr;
  void* user = nullptr;
};

// What both of Java's EGL interfaces need of a4l: EGLImpl (EGL10) and
// android.opengl.EGL14 call these with the handles their wrapper objects
// hold. Each passes through to Mesa except where a4l's own surfaces come in.

// peek_display's answer, remembered so egl_app_owns_display knows it later.
EGLDisplay egl_app_peek_display();
// Whether `display` is one egl_app_peek_display handed out.
bool egl_app_owns_display(EGLDisplay display);
// eglChooseConfig into `out` (room for `want`; null or 0 only counts). On a
// display with no pbuffer configs a pbuffer request is answered with window
// configs, and the configs a4l can make a window for come first.
EGLBoolean egl_app_choose_config(EGLDisplay display,
                                 const EGLint* attribs,
                                 EGLConfig* out,
                                 EGLint want,
                                 EGLint* num);
// eglCreateContext; an ES 2 context where an ES 1 one is asked of a config
// that renders no ES 1 (one egl_app_choose_config answered an ES 1 request
// with), which Mesa would refuse.
EGLContext egl_app_create_context(EGLDisplay display,
                                  EGLConfig config,
                                  EGLContext share,
                                  const EGLint* attribs);
// eglCreatePbufferSurface; an offscreen window where `config` has no pbuffer.
EGLSurface egl_app_create_pbuffer(EGLDisplay display,
                                  EGLConfig config,
                                  const EGLint* attribs);
// eglCreateWindowSurface on an android.view.Surface.
EGLSurface egl_app_create_window_surface(JNIEnv* env,
                                         jobject surface,
                                         EGLConfig config,
                                         const EGLint* attribs);
// The same on a SurfaceTexture, the producer's end of a TextureView.
EGLSurface egl_app_create_texture_surface(JNIEnv* env,
                                          jobject surface_texture,
                                          EGLConfig config,
                                          const EGLint* attribs);
// eglMakeCurrent, eglSwapBuffers and eglDestroySurface, each made where the
// app's native GL looks for the context when the surface is one a4l made.
EGLBoolean egl_app_make_current(EGLDisplay display,
                                EGLSurface draw,
                                EGLSurface read,
                                EGLContext context);
EGLBoolean egl_app_swap_buffers(EGLDisplay display, EGLSurface surface);
EGLBoolean egl_app_destroy_surface(EGLDisplay display, EGLSurface surface);
// The calling thread's current context, surface and display, and its last EGL
// error. Where egl_app_make_current bound the context for native GL, they are
// looked up there too: an app that finds no current context takes it for lost,
// and makes another.
EGLContext egl_app_current_context();
EGLSurface egl_app_current_surface(EGLint which);
EGLDisplay egl_app_current_display();
EGLint egl_app_get_error();
// After the app loads a native library that draws with GL: if this thread's
// context was made current on one of a4l's surfaces before there was native GL
// to bind it for, bind it again where the native GL looks for it, and route
// the thread as egl_app_make_current would have. A no-op otherwise.
void egl_app_route_current_to_native_gl();

// Register the EGLImpl natives on com.google.android.gles_jni.EGLImpl, storing
// `hooks`. Returns JNI_OK on success. Called from the runtime at VM boot once
// the GL device exists.
jint register_egl10(JNIEnv* env, const AclEgl10Hooks& hooks);

}  // namespace acl::gfx

#endif  // ACL_HAVE_GL
#endif  // ACL_GFX_EGL10_JNI_H
