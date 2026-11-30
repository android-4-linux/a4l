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
import android.opengl.GLSurfaceView;
import android.os.Bundle;
import android.util.Log;
import android.view.Gravity;
import android.view.View;
import android.view.Window;
import android.widget.FrameLayout;

import javax.microedition.khronos.egl.EGLConfig;
import javax.microedition.khronos.opengles.GL10;

public class Main extends Activity {
    static final String TAG = "acl";

    static native String nativeVersion();

    static native void nativeDraw();

    private int frames;

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        // No title bar, as a game's full-screen theme has: the content fills the window.
        requestWindowFeature(Window.FEATURE_NO_TITLE);
        Log.i(TAG, "GLNATIVE: allow_glsl_relaxed_es=" + System.getenv("allow_glsl_relaxed_es"));
        // Loaded before the GL thread starts, as Zwift's library is.
        System.loadLibrary("glnative");
        final FrameLayout root = new FrameLayout(this);
        final GLSurfaceView view = new GLSurfaceView(this);
        view.setEGLContextClientVersion(2);
        view.setRenderer(new GLSurfaceView.Renderer() {
            public void onSurfaceCreated(GL10 gl, EGLConfig c) {
                Log.i(TAG, "GLNATIVE: version " + nativeVersion());
            }

            public void onSurfaceChanged(GL10 gl, int w, int h) {
            }

            public void onDrawFrame(GL10 gl) {
                nativeDraw();
                if (++frames == 60) Log.i(TAG, "GLNATIVE: 60 frames");
            }
        });
        root.addView(view, new FrameLayout.LayoutParams(-1, -1));
        final View banner = new View(this);
        banner.setBackgroundColor(0xFFC02020);
        root.addView(banner, new FrameLayout.LayoutParams(-1, 96, Gravity.TOP));
        setContentView(root);
    }
}
