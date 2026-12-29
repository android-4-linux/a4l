// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; Android SDK docs (android.opengl.EGL14, GLES20). No
// GPL-3.0 sources.
//
// Offscreen GL through android.opengl.EGL14 on the default display, the way a player's
// placeholder surface (media3's PlaceholderSurface) sets it up before it has a view to draw in:
// initialize, choose a pbuffer config, make a context current on a pbuffer, clear it and read the
// pixel back. Then the same through EGL10 (see run10), and a triangle through GLES1 (see
// gles1). Logs a line for each, "EGL14: OK ..."
// or "EGL14: FAILED at <step> ...", and exits.
package com.acl.egl14;

import android.app.Activity;
import android.opengl.EGL14;
import android.opengl.EGLConfig;
import android.opengl.EGLContext;
import android.opengl.EGLDisplay;
import android.opengl.EGLSurface;
import android.opengl.GLES10;
import android.opengl.GLES11;
import android.opengl.GLES20;
import android.os.Bundle;
import android.util.Log;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;

public class Main extends Activity {
    static final String TAG = "acl";

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        if (System.getenv("A4L_TEST_EGL_WINDOW") != null) {
            // Once the window is up: an app that has one gets a display to make windows on.
            final android.view.View v = new android.view.View(this);
            setContentView(v);
            v.postDelayed(() -> {
                Log.i(TAG, texture());
                System.exit(0);
            }, 1500);
            return;
        }
        Log.i(TAG, "EGL14: " + run(new int[] {EGL14.EGL_SURFACE_TYPE, EGL14.EGL_PBUFFER_BIT}));
        // The surface type left out, as WebRTC's EglBase leaves it out: EGL then takes a window
        // to be asked for.
        Log.i(TAG, "EGL14 untyped: " + run(new int[0]));
        Log.i(TAG, run10());
        Log.i(TAG, gles1());
        Log.i(TAG, "EGL15: " + fence());
        System.exit(0);
    }

    static String fail(String step) {
        return "FAILED at " + step + " (error 0x" + Integer.toHexString(EGL14.eglGetError())
                + ")";
    }

    // The same through javax.microedition.khronos.egl.EGL10, the way an engine that renders
    // offscreen before it has a window does (Godot's, which Waze draws its map with). EGL10's
    // display is a4l's own, which is on Mesa's gbm platform when there is no GLSurfaceView:
    // that platform has no pbuffer configs, so the config is a window one and the pbuffer an
    // offscreen window.
    static String fail10(javax.microedition.khronos.egl.EGL10 egl, String step) {
        return "EGL10: FAILED at " + step + " (error 0x" + Integer.toHexString(egl.eglGetError())
                + ")";
    }

    static String run10() {
        final javax.microedition.khronos.egl.EGL10 egl =
                (javax.microedition.khronos.egl.EGL10)
                        javax.microedition.khronos.egl.EGLContext.getEGL();
        final javax.microedition.khronos.egl.EGLDisplay d =
                egl.eglGetDisplay(javax.microedition.khronos.egl.EGL10.EGL_DEFAULT_DISPLAY);
        if (d == javax.microedition.khronos.egl.EGL10.EGL_NO_DISPLAY) {
            return fail10(egl, "eglGetDisplay");
        }
        int[] ver = new int[2];
        if (!egl.eglInitialize(d, ver)) return fail10(egl, "eglInitialize");
        final int[] attrs = {javax.microedition.khronos.egl.EGL10.EGL_RENDERABLE_TYPE, 4,
                javax.microedition.khronos.egl.EGL10.EGL_RED_SIZE, 8,
                javax.microedition.khronos.egl.EGL10.EGL_GREEN_SIZE, 8,
                javax.microedition.khronos.egl.EGL10.EGL_BLUE_SIZE, 8,
                0x3142 /* EGL_RECORDABLE_ANDROID */, 1,
                javax.microedition.khronos.egl.EGL10.EGL_SURFACE_TYPE,
                javax.microedition.khronos.egl.EGL10.EGL_PBUFFER_BIT,
                javax.microedition.khronos.egl.EGL10.EGL_NONE};
        final javax.microedition.khronos.egl.EGLConfig[] configs =
                new javax.microedition.khronos.egl.EGLConfig[1];
        final int[] n = new int[1];
        if (!egl.eglChooseConfig(d, attrs, configs, 1, n) || n[0] < 1) {
            return fail10(egl, "eglChooseConfig");
        }
        final int[] ctxAttrs = {0x3098 /* EGL_CONTEXT_CLIENT_VERSION */, 2,
                javax.microedition.khronos.egl.EGL10.EGL_NONE};
        final javax.microedition.khronos.egl.EGLContext c = egl.eglCreateContext(d, configs[0],
                javax.microedition.khronos.egl.EGL10.EGL_NO_CONTEXT, ctxAttrs);
        if (c == null || c == javax.microedition.khronos.egl.EGL10.EGL_NO_CONTEXT) {
            return fail10(egl, "eglCreateContext");
        }
        final int[] pb = {javax.microedition.khronos.egl.EGL10.EGL_WIDTH, 4,
                javax.microedition.khronos.egl.EGL10.EGL_HEIGHT, 4,
                javax.microedition.khronos.egl.EGL10.EGL_NONE};
        final javax.microedition.khronos.egl.EGLSurface s =
                egl.eglCreatePbufferSurface(d, configs[0], pb);
        if (s == null || s == javax.microedition.khronos.egl.EGL10.EGL_NO_SURFACE) {
            return fail10(egl, "eglCreatePbufferSurface");
        }
        if (!egl.eglMakeCurrent(d, s, s, c)) return fail10(egl, "eglMakeCurrent");
        GLES20.glClearColor(0f, 1f, 0f, 1f);
        GLES20.glClear(GLES20.GL_COLOR_BUFFER_BIT);
        ByteBuffer px = ByteBuffer.allocateDirect(4);
        GLES20.glReadPixels(0, 0, 1, 1, GLES20.GL_RGBA, GLES20.GL_UNSIGNED_BYTE, px);
        String got = (px.get(0) & 0xff) + "," + (px.get(1) & 0xff) + "," + (px.get(2) & 0xff);
        egl.eglMakeCurrent(d, javax.microedition.khronos.egl.EGL10.EGL_NO_SURFACE,
                javax.microedition.khronos.egl.EGL10.EGL_NO_SURFACE,
                javax.microedition.khronos.egl.EGL10.EGL_NO_CONTEXT);
        egl.eglDestroySurface(d, s);
        egl.eglDestroyContext(d, c);
        return "EGL10: OK EGL " + ver[0] + "." + ver[1] + ", cleared pixel " + got;
    }

    // OpenGL ES 1 through android.opengl.GLES10 and GLES11: the version string, then a
    // triangle over the whole pbuffer from a vertex array and a color array, read back. A Mesa
    // built without GLES1 has no config for it.
    static String gles1() {
        final EGLDisplay d = EGL14.eglGetDisplay(EGL14.EGL_DEFAULT_DISPLAY);
        final int[] ver = new int[2];
        if (!EGL14.eglInitialize(d, ver, 0, ver, 1)) return "GLES1: FAILED at eglInitialize";
        final int[] attrs = {EGL14.EGL_RENDERABLE_TYPE, EGL14.EGL_OPENGL_ES_BIT,
                EGL14.EGL_RED_SIZE, 8, EGL14.EGL_GREEN_SIZE, 8, EGL14.EGL_BLUE_SIZE, 8,
                EGL14.EGL_SURFACE_TYPE, EGL14.EGL_PBUFFER_BIT, EGL14.EGL_NONE};
        final EGLConfig[] configs = new EGLConfig[1];
        final int[] n = new int[1];
        if (!EGL14.eglChooseConfig(d, attrs, 0, configs, 0, 1, n, 0) || n[0] < 1)
            return "GLES1: NONE";
        final EGLContext c = EGL14.eglCreateContext(d, configs[0], EGL14.EGL_NO_CONTEXT,
                new int[]{EGL14.EGL_CONTEXT_CLIENT_VERSION, 1, EGL14.EGL_NONE}, 0);
        final EGLSurface s = EGL14.eglCreatePbufferSurface(d, configs[0],
                new int[]{EGL14.EGL_WIDTH, 4, EGL14.EGL_HEIGHT, 4, EGL14.EGL_NONE}, 0);
        if (!EGL14.eglMakeCurrent(d, s, s, c)) return "GLES1: FAILED at eglMakeCurrent";
        try {
            final String version = GLES10.glGetString(GLES10.GL_VERSION);
            if (version == null || !version.contains("ES-CM"))
                return "GLES1: FAILED version " + version;
            final ByteBuffer at = ByteBuffer.allocateDirect(24).order(ByteOrder.nativeOrder());
            at.asFloatBuffer().put(new float[]{-1, -1, 3, -1, -1, 3});
            final ByteBuffer color = ByteBuffer.allocateDirect(12);
            for (int i = 0; i < 3; i++) color.put(new byte[]{0, 0, -1, -1});
            color.position(0);
            GLES10.glEnableClientState(GLES10.GL_VERTEX_ARRAY);
            GLES10.glEnableClientState(GLES10.GL_COLOR_ARRAY);
            GLES10.glVertexPointer(2, GLES10.GL_FLOAT, 0, at);
            GLES10.glColorPointer(4, GLES10.GL_UNSIGNED_BYTE, 0, color);
            GLES10.glDrawArrays(GLES10.GL_TRIANGLES, 0, 3);
            final ByteBuffer px = ByteBuffer.allocateDirect(4);
            GLES10.glReadPixels(1, 1, 1, 1, GLES10.GL_RGBA, GLES10.GL_UNSIGNED_BYTE, px);
            return "GLES1: OK buffer " + GLES11.glIsBuffer(1) + ", drawn pixel "
                    + (px.get(0) & 0xff) + "," + (px.get(1) & 0xff) + "," + (px.get(2) & 0xff);
        } catch (Throwable t) {
            return "GLES1: FAILED " + t;
        } finally {
            EGL14.eglMakeCurrent(d, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE,
                    EGL14.EGL_NO_CONTEXT);
            EGL14.eglDestroySurface(d, s);
            EGL14.eglDestroyContext(d, c);
        }
    }

    // A window surface on a SurfaceTexture, as Google Meet draws each video: a frame drawn and
    // swapped arrives at the texture.
    static String texture() {
        final EGLDisplay d = EGL14.eglGetDisplay(EGL14.EGL_DEFAULT_DISPLAY);
        final int[] ver = new int[2];
        if (!EGL14.eglInitialize(d, ver, 0, ver, 1)) return "EGL14 texture: " + fail("eglInitialize");
        final int[] attrs = {EGL14.EGL_RENDERABLE_TYPE, EGL14.EGL_OPENGL_ES2_BIT,
                EGL14.EGL_RED_SIZE, 8, EGL14.EGL_GREEN_SIZE, 8, EGL14.EGL_BLUE_SIZE, 8,
                EGL14.EGL_NONE};
        final EGLConfig[] configs = new EGLConfig[1];
        final int[] n = new int[1];
        if (!EGL14.eglChooseConfig(d, attrs, 0, configs, 0, 1, n, 0) || n[0] < 1)
            return "EGL14 texture: " + fail("eglChooseConfig");
        final EGLContext c = EGL14.eglCreateContext(d, configs[0], EGL14.EGL_NO_CONTEXT,
                new int[]{EGL14.EGL_CONTEXT_CLIENT_VERSION, 2, EGL14.EGL_NONE}, 0);
        final android.os.HandlerThread thread = new android.os.HandlerThread("frames");
        thread.start();
        final android.graphics.SurfaceTexture st = new android.graphics.SurfaceTexture(false);
        st.setDefaultBufferSize(64, 32);
        final java.util.concurrent.CountDownLatch frame =
                new java.util.concurrent.CountDownLatch(1);
        st.setOnFrameAvailableListener(t -> frame.countDown(),
                new android.os.Handler(thread.getLooper()));
        final EGLSurface s = EGL14.eglCreateWindowSurface(d, configs[0], st,
                new int[]{EGL14.EGL_NONE}, 0);
        if (s == null || s == EGL14.EGL_NO_SURFACE)
            return "EGL14 texture: " + fail("eglCreateWindowSurface");
        final int[] size = new int[2];
        EGL14.eglQuerySurface(d, s, EGL14.EGL_WIDTH, size, 0);
        EGL14.eglQuerySurface(d, s, EGL14.EGL_HEIGHT, size, 1);
        if (!EGL14.eglMakeCurrent(d, s, s, c)) return "EGL14 texture: " + fail("eglMakeCurrent");
        GLES20.glClearColor(0f, 0f, 1f, 1f);
        GLES20.glClear(GLES20.GL_COLOR_BUFFER_BIT);
        // The context is bound for native GL here: OpenGL ES 3 and EGL15 have to find it too.
        final long sync = android.opengl.GLES30.glFenceSync(
                android.opengl.GLES30.GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        if (sync == 0) return "EGL14 texture: " + fail("glFenceSync");
        android.opengl.GLES30.glDeleteSync(sync);
        final android.opengl.EGLSync fence = android.opengl.EGL15.eglCreateSync(d,
                android.opengl.EGL15.EGL_SYNC_FENCE, new long[]{EGL14.EGL_NONE}, 0);
        if (fence.equals(android.opengl.EGL15.EGL_NO_SYNC)
                || android.opengl.EGL15.eglClientWaitSync(d, fence,
                        android.opengl.EGL15.EGL_SYNC_FLUSH_COMMANDS_BIT, 5000000000L)
                        != android.opengl.EGL15.EGL_CONDITION_SATISFIED)
            return "EGL14 texture: " + fail("eglCreateSync");
        if (!EGL14.eglSwapBuffers(d, s)) return "EGL14 texture: " + fail("eglSwapBuffers");
        boolean came = false;
        try {
            came = frame.await(5, java.util.concurrent.TimeUnit.SECONDS);
        } catch (InterruptedException e) {
            Log.i(TAG, "interrupted");
        }
        EGL14.eglMakeCurrent(d, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_CONTEXT);
        EGL14.eglDestroySurface(d, s);
        EGL14.eglDestroyContext(d, c);
        return "EGL14 texture: " + (came ? "OK " : "FAILED: no frame, ") + size[0] + "x" + size[1];
    }

    // EGL15 and EGLExt, as WebRTC uses them for each frame it encodes: a fence after what was
    // drawn, waited for, and the frame's time. A native fence too, where the driver has them.
    static String fence() {
        final EGLDisplay d = EGL14.eglGetDisplay(EGL14.EGL_DEFAULT_DISPLAY);
        final int[] ver = new int[2];
        if (!EGL14.eglInitialize(d, ver, 0, ver, 1)) return fail("eglInitialize");
        final int[] attrs = {EGL14.EGL_RENDERABLE_TYPE, EGL14.EGL_OPENGL_ES2_BIT,
                EGL14.EGL_SURFACE_TYPE, EGL14.EGL_PBUFFER_BIT, EGL14.EGL_NONE};
        final EGLConfig[] configs = new EGLConfig[1];
        final int[] n = new int[1];
        if (!EGL14.eglChooseConfig(d, attrs, 0, configs, 0, 1, n, 0) || n[0] < 1)
            return fail("eglChooseConfig");
        final EGLContext c = EGL14.eglCreateContext(d, configs[0], EGL14.EGL_NO_CONTEXT,
                new int[]{EGL14.EGL_CONTEXT_CLIENT_VERSION, 2, EGL14.EGL_NONE}, 0);
        final EGLSurface s = EGL14.eglCreatePbufferSurface(d, configs[0],
                new int[]{EGL14.EGL_WIDTH, 4, EGL14.EGL_HEIGHT, 4, EGL14.EGL_NONE}, 0);
        if (!EGL14.eglMakeCurrent(d, s, s, c)) return fail("eglMakeCurrent");
        try {
            GLES20.glClear(GLES20.GL_COLOR_BUFFER_BIT);
            final android.opengl.EGLSync f = android.opengl.EGL15.eglCreateSync(d,
                    android.opengl.EGL15.EGL_SYNC_FENCE, new long[]{EGL14.EGL_NONE}, 0);
            if (f == null || f.equals(android.opengl.EGL15.EGL_NO_SYNC))
                return fail("eglCreateSync");
            final int waited = android.opengl.EGL15.eglClientWaitSync(d, f,
                    android.opengl.EGL15.EGL_SYNC_FLUSH_COMMANDS_BIT, 5000000000L);
            if (waited != android.opengl.EGL15.EGL_CONDITION_SATISFIED)
                return fail("eglClientWaitSync " + waited);
            final long[] status = new long[2];
            if (!android.opengl.EGL15.eglGetSyncAttrib(d, f,
                    android.opengl.EGL15.EGL_SYNC_STATUS, status, 1)
                    || status[1] != android.opengl.EGL15.EGL_SIGNALED)
                return fail("eglGetSyncAttrib " + status[1]);
            if (!android.opengl.EGL15.eglDestroySync(d, f)) return fail("eglDestroySync");
            if (!android.opengl.EGLExt.eglPresentationTimeANDROID(d, s, 1000000L))
                return fail("eglPresentationTimeANDROID");
            String nat = "none";
            if (EGL14.eglQueryString(d, EGL14.EGL_EXTENSIONS)
                    .contains("EGL_ANDROID_native_fence_sync")) {
                final android.opengl.EGLSync a = android.opengl.EGL15.eglCreateSync(d,
                        android.opengl.EGLExt.EGL_SYNC_NATIVE_FENCE_ANDROID,
                        new long[]{EGL14.EGL_NONE}, 0);
                GLES20.glFlush();
                final android.hardware.SyncFence sf =
                        android.opengl.EGLExt.eglDupNativeFenceFDANDROID(d, a);
                nat = !sf.isValid() ? "not valid"
                        : !sf.awaitForever() ? "not valid, never signaled"
                        : sf.getSignalTime() <= 0 || sf.getSignalTime() > System.nanoTime()
                        ? "not valid, signaled at " + sf.getSignalTime() : "signaled";
                sf.close();
                android.opengl.EGL15.eglDestroySync(d, a);
            }
            return "OK fence, native fence " + nat;
        } catch (Throwable t) {
            return "FAILED " + t;
        } finally {
            EGL14.eglMakeCurrent(d, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE,
                    EGL14.EGL_NO_CONTEXT);
            EGL14.eglDestroySurface(d, s);
            EGL14.eglDestroyContext(d, c);
        }
    }

    static String run(int[] surfaceType) {
        EGLDisplay d = EGL14.eglGetDisplay(EGL14.EGL_DEFAULT_DISPLAY);
        if (d == EGL14.EGL_NO_DISPLAY) return fail("eglGetDisplay");
        int[] ver = new int[2];
        if (!EGL14.eglInitialize(d, ver, 0, ver, 1)) return fail("eglInitialize");
        int[] common = {EGL14.EGL_RENDERABLE_TYPE, EGL14.EGL_OPENGL_ES2_BIT,
                EGL14.EGL_RED_SIZE, 8, EGL14.EGL_GREEN_SIZE, 8, EGL14.EGL_BLUE_SIZE, 8,
                EGL14.EGL_ALPHA_SIZE, 8, 0x3142 /* EGL_RECORDABLE_ANDROID */, 1, EGL14.EGL_NONE};
        int[] attrs = new int[surfaceType.length + common.length];
        System.arraycopy(surfaceType, 0, attrs, 0, surfaceType.length);
        System.arraycopy(common, 0, attrs, surfaceType.length, common.length);
        EGLConfig[] configs = new EGLConfig[1];
        int[] n = new int[1];
        if (!EGL14.eglChooseConfig(d, attrs, 0, configs, 0, 1, n, 0) || n[0] < 1)
            return fail("eglChooseConfig");
        int[] ctxAttrs = {EGL14.EGL_CONTEXT_CLIENT_VERSION, 2, EGL14.EGL_NONE};
        EGLContext c = EGL14.eglCreateContext(d, configs[0], EGL14.EGL_NO_CONTEXT, ctxAttrs, 0);
        if (c == EGL14.EGL_NO_CONTEXT) return fail("eglCreateContext");
        int[] pb = {EGL14.EGL_WIDTH, 1, EGL14.EGL_HEIGHT, 1, EGL14.EGL_NONE};
        EGLSurface s = EGL14.eglCreatePbufferSurface(d, configs[0], pb, 0);
        if (s == EGL14.EGL_NO_SURFACE) return fail("eglCreatePbufferSurface");
        if (!EGL14.eglMakeCurrent(d, s, s, c)) return fail("eglMakeCurrent");
        GLES20.glClearColor(0f, 1f, 0f, 1f);
        GLES20.glClear(GLES20.GL_COLOR_BUFFER_BIT);
        ByteBuffer px = ByteBuffer.allocateDirect(4);
        GLES20.glReadPixels(0, 0, 1, 1, GLES20.GL_RGBA, GLES20.GL_UNSIGNED_BYTE, px);
        String got = (px.get(0) & 0xff) + "," + (px.get(1) & 0xff) + "," + (px.get(2) & 0xff);
        EGL14.eglMakeCurrent(d, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_CONTEXT);
        EGL14.eglDestroySurface(d, s);
        EGL14.eglDestroyContext(d, c);
        return "OK EGL " + ver[0] + "." + ver[1] + ", cleared pixel " + got;
    }
}
