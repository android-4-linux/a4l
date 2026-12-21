// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; Android SDK docs (android.opengl.GLSurfaceView,
// GLSurfaceView.Renderer, GLES20). No GPL-3.0 sources.
//
// A GLSurfaceView that fills the window with one color, frame after frame, as a game does.
// Logs `GLF: size WxH` when its surface changes size and exits after 10 s.
package com.acl.glfill;

import android.app.Activity;
import android.opengl.GLES20;
import android.opengl.GLSurfaceView;
import android.os.Bundle;
import android.os.Handler;
import android.util.Log;
import javax.microedition.khronos.egl.EGLConfig;
import javax.microedition.khronos.opengles.GL10;

public class Main extends Activity {
    static final String TAG = "acl";

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        final GLSurfaceView view = new GLSurfaceView(this);
        view.setEGLContextClientVersion(2);
        view.setRenderer(new GLSurfaceView.Renderer() {
            public void onSurfaceCreated(GL10 gl, EGLConfig config) {}
            public void onSurfaceChanged(GL10 gl, int w, int h) {
                GLES20.glViewport(0, 0, w, h);
                Log.i(TAG, "GLF: size " + w + "x" + h);
            }
            public void onDrawFrame(GL10 gl) {
                GLES20.glClearColor(0.9f, 0.5f, 0.1f, 1f);
                GLES20.glClear(GLES20.GL_COLOR_BUFFER_BIT);
            }
        });
        setContentView(view);
        new Handler(getMainLooper()).postDelayed(new Runnable() {
            public void run() {
                Log.i(TAG, "GLF: done");
                System.exit(0);
            }
        }, 10000);
    }
}
