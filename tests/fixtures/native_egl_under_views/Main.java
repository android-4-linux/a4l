// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; Android SDK docs (SurfaceView, SurfaceHolder,
// System.loadLibrary). No GPL-3.0 sources.
//
// A screen drawn by an engine through native EGL, opened from an app's own views: what a
// Flutter screen in an app that is otherwise built of views is. The whole window is not the
// engine's, as it is for an app whose first Activity is a Flutter one.
//
// Main, the launcher, shows a plain view and starts Screen. Screen lays an EngineView (a
// SurfaceView subclass) over the whole window and a red banner view over its top, and hands
// the view's Surface to the library (native_egl.c), which draws green and blue halves with a
// light band along the bottom from a thread of its own. The test reads the colors off a
// screenshot.
//
// With A4L_TEST_WHOLE set, Main is itself the engine's screen, with no view beside it, and the
// engine asks for its display while Main is made, as Flutter's does.
//
// With A4L_TEST_STALL set, a popup is opened once the engine draws, a view of it is
// invalidated, and work posted after that turns the banner yellow.
package com.acl.nativeegl;

import android.app.Activity;
import android.content.Intent;
import android.graphics.PixelFormat;
import android.graphics.SurfaceTexture;
import android.media.ImageReader;
import android.os.Bundle;
import android.util.Log;
import android.view.Gravity;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.widget.FrameLayout;
import android.widget.PopupWindow;

public class Main extends Activity {
    static final int BANNER_HEIGHT = 96;

    static {
        System.loadLibrary("nativeegl");
    }

    static native boolean start(Surface surface, Surface reader, Surface texture,
            int width, int height);
    static native void stop();
    static native void early();

    static void log(String s) {
        Log.i("acl", "NATIVEEGL: " + s);
    }

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        if (System.getenv("A4L_TEST_WHOLE") != null) {
            early();
            setContentView(new EngineView(this));
            return;
        }
        final View plain = new View(this);
        plain.setBackgroundColor(0xFF404040);
        setContentView(plain);
        plain.postDelayed(new Runnable() {
            @Override public void run() {
                startActivity(new Intent(Main.this, Screen.class));
            }
        }, 300);
    }

    public static class Screen extends Activity {
        @Override
        protected void onCreate(Bundle b) {
            super.onCreate(b);
            final FrameLayout root = new FrameLayout(this);
            root.addView(new EngineView(this), new FrameLayout.LayoutParams(
                    FrameLayout.LayoutParams.MATCH_PARENT,
                    FrameLayout.LayoutParams.MATCH_PARENT));
            final View banner = new View(this);
            banner.setBackgroundColor(0xFFC02020);
            root.addView(banner, new FrameLayout.LayoutParams(
                    FrameLayout.LayoutParams.MATCH_PARENT, BANNER_HEIGHT, Gravity.TOP));
            setContentView(root);
            log("screen created");
            if (System.getenv("A4L_TEST_STALL") != null) stall(root, banner);
        }

        private void stall(final View root, final View banner) {
            root.postDelayed(new Runnable() {
                @Override public void run() {
                    final View content = new View(Screen.this);
                    content.setBackgroundColor(0xFF808080);
                    new PopupWindow(content, 40, 40).showAtLocation(
                            root, Gravity.CENTER, 0, 0);
                    root.postDelayed(new Runnable() {
                        @Override public void run() {
                            // Its window's traversal is scheduled, behind a sync barrier.
                            content.invalidate();
                            root.post(new Runnable() {
                                @Override public void run() {
                                    banner.setBackgroundColor(0xFFC0C020);
                                    log("posted work ran");
                                }
                            });
                        }
                    }, 1500);
                }
            }, 2500);
        }
    }

    /** What an engine's view is: a SurfaceView subclass whose Surface goes to native code. */
    static class EngineView extends SurfaceView implements SurfaceHolder.Callback {
        private boolean mStarted;
        private ImageReader mReader;
        private SurfaceTexture mTexture;

        EngineView(Activity a) {
            super(a);
            getHolder().addCallback(this);
        }

        @Override public void surfaceCreated(SurfaceHolder holder) {
            log("surfaceCreated");
        }

        @Override public void surfaceChanged(SurfaceHolder holder, int format, int w, int h) {
            log("surfaceChanged " + w + "x" + h);
            if (!mStarted) {
                mReader = ImageReader.newInstance(64, 48, PixelFormat.RGBA_8888, 3);
                mTexture = new SurfaceTexture(false);
                mTexture.setDefaultBufferSize(80, 56);
                mTexture.setOnFrameAvailableListener(t -> log("a frame for the texture"));
                mStarted = start(holder.getSurface(), mReader.getSurface(),
                        new Surface(mTexture), w, h);
                log("engine started=" + mStarted);
            }
        }

        @Override public void surfaceDestroyed(SurfaceHolder holder) {
            log("surfaceDestroyed");
            stop();
            mStarted = false;
        }
    }
}
