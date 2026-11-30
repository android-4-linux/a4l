// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; Android SDK docs (android.opengl.GLSurfaceView,
// GLSurfaceView.Renderer). No GPL-3.0 sources.
//
// A game's screen: a GLSurfaceView whose context Java's EGL makes current, and whose
// renderer draws in native code, as Zwift's does. On the GL thread the native side asks GL
// for its version, as an engine does before it picks a renderer, then clears to green each
// frame. Logged as `GLNATIVE: ...`; the test reads the log and a screenshot.
package com.acl.glnative;

import android.app.Activity;
import android.opengl.GLSurfaceView;
import android.os.Bundle;
import android.util.Log;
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
        setContentView(root);
    }
}
