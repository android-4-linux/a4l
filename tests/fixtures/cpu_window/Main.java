// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; Android SDK docs (android.view.SurfaceView,
// SurfaceHolder.Callback). No GPL-3.0 sources.
//
// A video player with a decoder of its own: native code writes the pictures into the
// SurfaceView's window with the CPU (cpu_window.c). One view after another, each 640x360:
// a class of the app's own, which a4l takes for an engine's, in RGBA_8888 and RGB_565, and
// the platform's, which it takes for a video's, in RGBX_8888. Each has its colors in other
// quadrants, so that a picture left from the one before is seen. Logged as `CPUWIN: ...`;
// the test reads a screenshot of each.
package com.acl.cpuwin;

import android.app.Activity;
import android.content.Context;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.view.Gravity;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.widget.FrameLayout;

public class Main extends Activity {
    static final int W = 640, H = 360, SHOWN_MS = 4000;
    static final int RGBA_8888 = 1, RGBX_8888 = 2, RGB_565 = 4;

    static native int draw(android.view.Surface s, int format, int first);
    static native long window(android.view.Surface s);
    static native int lockAfter(long window);

    private final Handler mHandler = new Handler(Looper.getMainLooper());
    private FrameLayout mRoot;

    static void log(String s) {
        Log.i("acl", "CPUWIN: " + s);
    }

    static final class PlayerView extends SurfaceView {
        PlayerView(Context c) {
            super(c);
        }
    }

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        System.loadLibrary("cpuwin");
        mRoot = new FrameLayout(this);
        mRoot.setBackgroundColor(0xFF101010);
        setContentView(mRoot);
        mHandler.postDelayed(new Runnable() {
            @Override public void run() {
                show(0);
            }
        }, 500);
    }

    private void show(final int step) {
        if (step == 3) {
            log("done");
            return;
        }
        final SurfaceView view = step < 2 ? new PlayerView(this) : new SurfaceView(this);
        final int format = step == 0 ? RGBA_8888 : step == 1 ? RGB_565 : RGBX_8888;
        final long[] window = new long[1];
        view.getHolder().addCallback(new SurfaceHolder.Callback() {
            @Override public void surfaceCreated(final SurfaceHolder holder) {
                new Thread("player") {
                    @Override public void run() {
                        window[0] = window(holder.getSurface());
                        final int rc = draw(holder.getSurface(), format, step);
                        log(rc == 0 ? "drawn " + step : "FAILED " + step + " at " + rc);
                    }
                }.start();
            }

            @Override public void surfaceChanged(SurfaceHolder holder, int f, int w, int h) {
            }

            @Override public void surfaceDestroyed(SurfaceHolder holder) {
            }
        });
        mRoot.addView(view, new FrameLayout.LayoutParams(W, H, Gravity.CENTER));
        mHandler.postDelayed(new Runnable() {
            @Override public void run() {
                mRoot.removeView(view);
                mHandler.postDelayed(new Runnable() {
                    @Override public void run() {
                        log("after " + step + ": " + (lockAfter(window[0]) != 0));
                        show(step + 1);
                    }
                }, 300);
            }
        }, SHOWN_MS);
    }
}
