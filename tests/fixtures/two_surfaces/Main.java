// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; Android SDK docs (SurfaceView.setZOrderMediaOverlay,
// android.opengl.EGL14, GLES20). No GPL-3.0 sources.
//
// A video call's screen: the other side's picture over the whole window and the camera's own
// in a corner over it, each a SurfaceView that is drawn into with GL. What such an app does
// first is as WebRTC does it: a context on EGL14's default display while there is no view to
// draw into, and one context set up and torn down again, eglTerminate and all, beside it.
//
// Main shows a plain view and starts Call. Call's remote view is green. The camera's, 240x160
// in the top right corner, is yellow over magenta. A red bar lies over the remote view's lower
// edge, and a white one over the lower edge of the camera's. After 40 frames of both the
// camera's view is hidden, and shown again 40 frames of the remote's later.
package com.acl.twosurf;

import android.app.Activity;
import android.content.Intent;
import android.opengl.EGL14;
import android.opengl.EGLConfig;
import android.opengl.EGLContext;
import android.opengl.EGLDisplay;
import android.opengl.EGLSurface;
import android.opengl.GLES20;
import android.os.Bundle;
import android.util.Log;
import android.view.Gravity;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.widget.FrameLayout;

public class Main extends Activity {
    static final int CAM_W = 240, CAM_H = 160, BAR = 60;

    static void log(String s) {
        Log.i("acl", "TWOSURF: " + s);
    }

    static String error(String step) {
        return "FAILED at " + step + " (error 0x" + Integer.toHexString(EGL14.eglGetError()) + ")";
    }

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        final View plain = new View(this);
        plain.setBackgroundColor(0xFF404040);
        setContentView(plain);
        plain.postDelayed(() -> startActivity(new Intent(this, Call.class)), 300);
    }

    /** A display, a config and a context, as WebRTC's EglBase holds them. */
    static final class Base {
        final EGLDisplay display;
        final EGLConfig config;
        final EGLContext context;

        Base(EGLContext shared) {
            display = EGL14.eglGetDisplay(EGL14.EGL_DEFAULT_DISPLAY);
            final int[] v = new int[2];
            if (!EGL14.eglInitialize(display, v, 0, v, 1)) {
                throw new IllegalStateException(error("eglInitialize"));
            }
            final EGLConfig[] configs = new EGLConfig[1];
            final int[] n = new int[1];
            // No EGL_SURFACE_TYPE: a window is what EGL then takes to be asked for.
            if (!EGL14.eglChooseConfig(display, new int[] {EGL14.EGL_RED_SIZE, 8,
                    EGL14.EGL_GREEN_SIZE, 8, EGL14.EGL_BLUE_SIZE, 8, EGL14.EGL_RENDERABLE_TYPE,
                    EGL14.EGL_OPENGL_ES2_BIT, EGL14.EGL_NONE}, 0, configs, 0, 1, n, 0)
                    || n[0] < 1) {
                throw new IllegalStateException(error("eglChooseConfig"));
            }
            config = configs[0];
            context = EGL14.eglCreateContext(display, config, shared,
                    new int[] {EGL14.EGL_CONTEXT_CLIENT_VERSION, 2, EGL14.EGL_NONE}, 0);
            if (context == null || context.equals(EGL14.EGL_NO_CONTEXT)) {
                throw new IllegalStateException(error("eglCreateContext"));
            }
        }

        void release() {
            EGL14.eglMakeCurrent(display, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE,
                    EGL14.EGL_NO_CONTEXT);
            EGL14.eglDestroyContext(display, context);
            EGL14.eglReleaseThread();
            EGL14.eglTerminate(display);
        }
    }

    public static class Call extends Activity {
        @Override
        protected void onCreate(Bundle b) {
            super.onCreate(b);
            final Base root;
            try {
                root = new Base(EGL14.EGL_NO_CONTEXT);
                new Base(root.context).release();
            } catch (IllegalStateException e) {
                log(e.getMessage());
                return;
            }
            final FrameLayout all = new FrameLayout(this);
            all.setBackgroundColor(0xFF2020C0);
            final Picture remote = new Picture(this, "remote", root, 0xFF20C020, 0xFF20C020);
            final Picture camera = new Picture(this, "camera", root, 0xFFE0C020, 0xFFC020C0);
            camera.setZOrderMediaOverlay(true);
            all.addView(remote);
            all.addView(camera, new FrameLayout.LayoutParams(CAM_W, CAM_H,
                    Gravity.TOP | Gravity.RIGHT));
            final View red = new View(this), white = new View(this);
            red.setBackgroundColor(0xFFC02020);
            white.setBackgroundColor(0xFFFFFFFF);
            all.addView(red, new FrameLayout.LayoutParams(
                    FrameLayout.LayoutParams.MATCH_PARENT, BAR, Gravity.BOTTOM));
            final FrameLayout.LayoutParams at = new FrameLayout.LayoutParams(CAM_W, 20,
                    Gravity.TOP | Gravity.RIGHT);
            at.topMargin = CAM_H - 20;
            all.addView(white, at);
            setContentView(all);
            final boolean[] hidden = new boolean[1];
            all.postDelayed(new Runnable() {
                @Override public void run() {
                    if (remote.frames < 40 || camera.frames < 40) {
                        all.postDelayed(this, 50);
                        return;
                    }
                    log("both drawn");
                    all.postDelayed(() -> {
                        hidden[0] = true;
                        camera.setVisibility(View.GONE);
                        log("camera hidden");
                    }, 4000);
                    all.postDelayed(() -> {
                        camera.frames = 0;
                        camera.setVisibility(View.VISIBLE);
                        log("camera shown again");
                    }, 8000);
                }
            }, 50);
        }
    }

    /** One picture, drawn on a thread of its own: `top` over `bottom`. */
    static final class Picture extends SurfaceView implements SurfaceHolder.Callback, Runnable {
        private final String mName;
        private final Base mRoot;
        private final int mTop, mBottom;
        private volatile boolean mRunning;
        private volatile int mWidth, mHeight;
        private Thread mThread;
        volatile int frames;

        Picture(Activity a, String name, Base root, int top, int bottom) {
            super(a);
            mName = name;
            mRoot = root;
            mTop = top;
            mBottom = bottom;
            getHolder().addCallback(this);
        }

        @Override public void surfaceCreated(SurfaceHolder holder) {
            log(mName + " surfaceCreated valid=" + holder.getSurface().isValid());
        }

        @Override public void surfaceChanged(SurfaceHolder holder, int format, int w, int h) {
            log(mName + " surfaceChanged " + w + "x" + h);
            mWidth = w;
            mHeight = h;
            if (mThread != null) return;
            mRunning = true;
            mThread = new Thread(this, mName + "-render");
            mThread.start();
        }

        @Override public void surfaceDestroyed(SurfaceHolder holder) {
            log(mName + " surfaceDestroyed");
            mRunning = false;
            final Thread t = mThread;
            mThread = null;
            if (t == null) return;
            try {
                t.join(2000);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            }
        }

        private static void clear(int color) {
            GLES20.glClearColor((color >> 16 & 0xff) / 255f, (color >> 8 & 0xff) / 255f,
                    (color & 0xff) / 255f, 1f);
            GLES20.glClear(GLES20.GL_COLOR_BUFFER_BIT);
        }

        @Override public void run() {
            final Base own;
            try {
                own = new Base(mRoot.context);
            } catch (IllegalStateException e) {
                log(mName + " " + e.getMessage());
                return;
            }
            final EGLSurface s = EGL14.eglCreateWindowSurface(own.display, own.config,
                    getHolder().getSurface(), new int[] {EGL14.EGL_NONE}, 0);
            if (s == null || s.equals(EGL14.EGL_NO_SURFACE)) {
                log(mName + " " + error("eglCreateWindowSurface"));
                return;
            }
            if (!EGL14.eglMakeCurrent(own.display, s, s, own.context)) {
                log(mName + " " + error("eglMakeCurrent"));
                return;
            }
            while (mRunning) {
                final int w = mWidth, h = mHeight;
                GLES20.glViewport(0, 0, w, h);
                GLES20.glDisable(GLES20.GL_SCISSOR_TEST);
                clear(mBottom);
                GLES20.glEnable(GLES20.GL_SCISSOR_TEST);
                GLES20.glScissor(0, h / 2, w, h - h / 2);  // GL's origin is the lower left
                clear(mTop);
                if (!EGL14.eglSwapBuffers(own.display, s)) {
                    log(mName + " " + error("eglSwapBuffers"));
                    return;
                }
                frames++;
                try {
                    Thread.sleep(16);
                } catch (InterruptedException e) {
                    break;
                }
            }
            EGL14.eglMakeCurrent(own.display, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE,
                    EGL14.EGL_NO_CONTEXT);
            EGL14.eglDestroySurface(own.display, s);
            own.release();
        }
    }
}
