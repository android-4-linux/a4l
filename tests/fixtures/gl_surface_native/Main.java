// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; Android SDK docs (android.opengl.GLSurfaceView,
// GLSurfaceView.Renderer). No GPL-3.0 sources.
//
// A game's screen: a GLSurfaceView whose context Java's EGL makes current, and whose
// renderer draws in native code, as Zwift's does. On the GL thread the native side asks GL
// for its version, as an engine does before it picks a renderer, then clears to green each
// frame. A red banner view lies over the top of the picture, as Zwift lays its text field
// over the game. It also reports Mesa's allow_glsl_relaxed_es as its process has it. Logged
// as `GLNATIVE: ...`; the test reads the log and a screenshot.
package com.acl.glnative;

import android.app.Activity;
import android.opengl.EGL14;
import android.opengl.GLSurfaceView;
import android.os.Bundle;
import android.util.Log;
import android.view.Gravity;
import android.view.View;
import android.view.Window;
import android.widget.FrameLayout;

import javax.microedition.khronos.egl.EGL10;
import javax.microedition.khronos.egl.EGLConfig;
import javax.microedition.khronos.opengles.GL10;

public class Main extends Activity {
    static final String TAG = "acl";

    static native String nativeVersion();

    static native void nativeDraw();

    // 0, or the step that failed (gl_native.c).
    static native int nativeSurfaceTexture(android.graphics.SurfaceTexture st, float[] matrix);

    // 0, or the check that failed (gl_native.c).
    static native int nativeLinked();

    private int frames;

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        // No title bar, as a game's full-screen theme has: the content fills the window.
        requestWindowFeature(Window.FEATURE_NO_TITLE);
        Log.i(TAG, "GLNATIVE: allow_glsl_relaxed_es=" + System.getenv("allow_glsl_relaxed_es"));
        // Loaded before the GL thread starts, as Zwift's library is.
        System.loadLibrary("glnative");
        Log.i(TAG, "GLNATIVE: fonts and Vulkan result=" + nativeLinked());
        final FrameLayout root = new FrameLayout(this);
        if (System.getenv("ACL_TEST_EGL14") != null) {
            root.addView(egl14View(), new FrameLayout.LayoutParams(-1, -1));
            final View over = new View(this);
            over.setBackgroundColor(0xFFC02020);
            root.addView(over, new FrameLayout.LayoutParams(-1, 96, Gravity.TOP));
            setContentView(root);
            return;
        }
        final GLSurfaceView view = new GLSurfaceView(this);
        view.setEGLContextClientVersion(2);
        view.setRenderer(new GLSurfaceView.Renderer() {
            public void onSurfaceCreated(GL10 gl, EGLConfig c) {
                Log.i(TAG, "GLNATIVE: version " + nativeVersion());
                final android.graphics.SurfaceTexture st =
                        new android.graphics.SurfaceTexture(false);
                final float[] matrix = new float[16];
                st.getTransformMatrix(matrix);
                Log.i(TAG, "GLNATIVE: ASurfaceTexture result=" + nativeSurfaceTexture(st, matrix));
                st.release();
            }

            public void onSurfaceChanged(GL10 gl, int w, int h) {
            }

            public void onDrawFrame(GL10 gl) {
                nativeDraw();
                if (++frames == 60) {
                    currentSeen();
                    Log.i(TAG, "GLNATIVE: 60 frames");
                }
            }
        });
        root.addView(view, new FrameLayout.LayoutParams(-1, -1));
        final View banner = new View(this);
        banner.setBackgroundColor(0xFFC02020);
        root.addView(banner, new FrameLayout.LayoutParams(-1, 96, Gravity.TOP));
        setContentView(root);
    }

    // A map view's screen (Mapbox's): a plain SurfaceView, and a render thread that sets
    // EGL up through android.opengl.EGL14 on the default display once the view has its
    // surface, makes a window surface on it, and draws in native code.
    private View egl14View() {
        final android.view.SurfaceView view = new android.view.SurfaceView(this);
        view.getHolder().addCallback(new android.view.SurfaceHolder.Callback() {
            public void surfaceCreated(final android.view.SurfaceHolder holder) {
                new Thread(new Runnable() {
                    public void run() {
                        egl14Render(holder);
                    }
                }, "egl14-render").start();
            }

            public void surfaceChanged(android.view.SurfaceHolder h, int f, int w, int ht) {
            }

            public void surfaceDestroyed(android.view.SurfaceHolder h) {
            }
        });
        return view;
    }

    private void egl14Render(android.view.SurfaceHolder holder) {
        // A map view's renderer does not start on a Surface that is not valid.
        if (!holder.getSurface().isValid()) {
            Log.i(TAG, "GLNATIVE: the view's Surface is not valid");
            return;
        }
        final android.opengl.EGLDisplay dpy =
                android.opengl.EGL14.eglGetDisplay(android.opengl.EGL14.EGL_DEFAULT_DISPLAY);
        final int[] version = new int[2];
        if (!android.opengl.EGL14.eglInitialize(dpy, version, 0, version, 1)) {
            Log.i(TAG, "GLNATIVE: EGL14 eglInitialize failed");
            return;
        }
        final int[] want = {
            android.opengl.EGL14.EGL_RENDERABLE_TYPE, android.opengl.EGL14.EGL_OPENGL_ES2_BIT,
            android.opengl.EGL14.EGL_SURFACE_TYPE, android.opengl.EGL14.EGL_WINDOW_BIT,
            android.opengl.EGL14.EGL_RED_SIZE, 8, android.opengl.EGL14.EGL_GREEN_SIZE, 8,
            android.opengl.EGL14.EGL_BLUE_SIZE, 8, android.opengl.EGL14.EGL_NONE};
        final android.opengl.EGLConfig[] configs = new android.opengl.EGLConfig[1];
        final int[] n = new int[1];
        if (!android.opengl.EGL14.eglChooseConfig(dpy, want, 0, configs, 0, 1, n, 0)
                || n[0] < 1) {
            Log.i(TAG, "GLNATIVE: EGL14 found no config");
            return;
        }
        final android.opengl.EGLContext ctx = android.opengl.EGL14.eglCreateContext(dpy,
                configs[0], android.opengl.EGL14.EGL_NO_CONTEXT,
                new int[] {android.opengl.EGL14.EGL_CONTEXT_CLIENT_VERSION, 2,
                           android.opengl.EGL14.EGL_NONE}, 0);
        final android.opengl.EGLSurface win = android.opengl.EGL14.eglCreateWindowSurface(dpy,
                configs[0], holder.getSurface(), new int[] {android.opengl.EGL14.EGL_NONE}, 0);
        if (win == null || win.equals(android.opengl.EGL14.EGL_NO_SURFACE)) {
            Log.i(TAG, "GLNATIVE: EGL14 made no window surface, error 0x"
                    + Integer.toHexString(android.opengl.EGL14.eglGetError()));
            return;
        }
        if (!android.opengl.EGL14.eglMakeCurrent(dpy, win, win, ctx)) {
            Log.i(TAG, "GLNATIVE: EGL14 eglMakeCurrent failed");
            return;
        }
        Log.i(TAG, "GLNATIVE: version " + nativeVersion());
        for (int i = 1; i <= 600; i++) {
            nativeDraw();
            if (!android.opengl.EGL14.eglSwapBuffers(dpy, win)) {
                Log.i(TAG, "GLNATIVE: EGL14 eglSwapBuffers failed at frame " + i);
                return;
            }
            // A second window, on a Surface made on a SurfaceTexture, while the first is
            // drawn into: an app's second map in a TextureView. It is that texture's, and
            // the view's window goes on being swapped and shown.
            if (i == 30) {
                final android.graphics.SurfaceTexture st =
                        new android.graphics.SurfaceTexture(false);
                st.setDefaultBufferSize(64, 64);
                final android.opengl.EGLSurface second =
                        android.opengl.EGL14.eglCreateWindowSurface(dpy, configs[0],
                                new android.view.Surface(st),
                                new int[] {android.opengl.EGL14.EGL_NONE}, 0);
                Log.i(TAG, "GLNATIVE: a second window on a SurfaceTexture made="
                        + (second != null
                                && !second.equals(android.opengl.EGL14.EGL_NO_SURFACE)));
                // Native code finds the context on it too: a second map's renderer asks
                // GL for its strings first, and a null one ends it.
                android.opengl.EGL14.eglMakeCurrent(dpy, second, second, ctx);
                final String v = nativeVersion();
                Log.i(TAG, "GLNATIVE: fences on the second window: " + fences(dpy));
                final boolean swapped = android.opengl.EGL14.eglSwapBuffers(dpy, second);
                android.opengl.EGL14.eglMakeCurrent(dpy, win, win, ctx);
                Log.i(TAG, "GLNATIVE: on the second window native GL="
                        + (v != null && v.startsWith("OpenGL ES")) + " swap=" + swapped);
            }
            if (i == 60) {
                currentSeen();
                Log.i(TAG, "GLNATIVE: 60 frames");
            }
        }
    }

    // Java's OpenGL ES 3 and EGL15 calls reach the context where it is bound for native GL.
    private static String fences(android.opengl.EGLDisplay dpy) {
        final long sync = android.opengl.GLES30.glFenceSync(
                android.opengl.GLES30.GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        if (sync == 0) return "glFenceSync gave 0";
        android.opengl.GLES30.glDeleteSync(sync);
        final android.opengl.EGLSync fence = android.opengl.EGL15.eglCreateSync(dpy,
                android.opengl.EGL15.EGL_SYNC_FENCE, new long[] {EGL14.EGL_NONE}, 0);
        if (fence == null || fence.equals(android.opengl.EGL15.EGL_NO_SYNC))
            return "eglCreateSync gave none, error 0x"
                    + Integer.toHexString(EGL14.eglGetError());
        final int waited = android.opengl.EGL15.eglClientWaitSync(dpy, fence,
                android.opengl.EGL15.EGL_SYNC_FLUSH_COMMANDS_BIT, 5000000000L);
        android.opengl.EGL15.eglDestroySync(dpy, fence);
        return waited == android.opengl.EGL15.EGL_CONDITION_SATISFIED ? "ok"
                : "eglClientWaitSync gave 0x" + Integer.toHexString(waited);
    }

    // What is current, as Java's EGL10 and EGL14 have it, on a thread that draws in native
    // code, and an error from the last call but none after it was read.
    private static void currentSeen() {
        EGL10 egl = (EGL10)
                javax.microedition.khronos.egl.EGLContext.getEGL();
        boolean ten = !EGL10.EGL_NO_CONTEXT.equals(egl.eglGetCurrentContext())
                && !EGL10.EGL_NO_SURFACE.equals(egl.eglGetCurrentSurface(EGL10.EGL_DRAW))
                && !EGL10.EGL_NO_DISPLAY.equals(egl.eglGetCurrentDisplay());
        boolean fourteen = !EGL14.EGL_NO_CONTEXT.equals(EGL14.eglGetCurrentContext())
                && !EGL14.EGL_NO_SURFACE.equals(EGL14.eglGetCurrentSurface(EGL14.EGL_DRAW))
                && !EGL14.EGL_NO_DISPLAY.equals(EGL14.eglGetCurrentDisplay());
        EGL14.eglGetError();
        // A surface and no context: EGL_BAD_MATCH, and the current one stays.
        boolean made = EGL14.eglMakeCurrent(EGL14.eglGetCurrentDisplay(),
                EGL14.eglGetCurrentSurface(EGL14.EGL_DRAW),
                EGL14.eglGetCurrentSurface(EGL14.EGL_READ), EGL14.EGL_NO_CONTEXT);
        int error = EGL14.eglGetError();
        Log.i(TAG, "GLNATIVE: current EGL10=" + ten + " EGL14=" + fourteen + " bad=" + !made
                + " error=" + (error != EGL14.EGL_SUCCESS)
                + " then=" + (EGL14.eglGetError() == EGL14.EGL_SUCCESS));
    }
}
