// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture for tests/integration/run_window_again_test.py.
// Compiled against AOSP android.jar stubs (Apache-2.0). No GPL-3.0 sources.
//
// An app whose screen is opened from outside, shows one color and finishes: what Play
// services is to the apps that ask it for an account. Each opening is another window of the
// same process. Once the first has closed, a thread of the app's looks at what GL there is,
// with a pbuffer of its own on the default display, and ends the display when it is done.
//
// Logs "AGAIN:" lines.
package com.acl.again;

import android.app.Activity;
import android.content.Context;
import android.graphics.Canvas;
import android.os.Bundle;
import android.util.Log;
import android.view.View;

import javax.microedition.khronos.egl.EGL10;
import javax.microedition.khronos.egl.EGLConfig;
import javax.microedition.khronos.egl.EGLContext;
import javax.microedition.khronos.egl.EGLDisplay;
import javax.microedition.khronos.egl.EGLSurface;

public class Main extends Activity {
    private static int opened;

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        final int n = ++opened;
        setContentView(new Face(this, n));
    }

    @Override protected void onDestroy() {
        super.onDestroy();
        if (opened != 1) return;
        new Thread("probe") {
            @Override public void run() {
                Log.i("acl", "AGAIN: probe " + probe());
            }
        }.start();
    }

    private static String probe() {
        final EGL10 egl = (EGL10) EGLContext.getEGL();
        final EGLDisplay d = egl.eglGetDisplay(EGL10.EGL_DEFAULT_DISPLAY);
        if (!egl.eglInitialize(d, new int[2])) return "has no display";
        final EGLConfig[] config = new EGLConfig[1];
        final int[] count = new int[1];
        egl.eglChooseConfig(d, new int[] {EGL10.EGL_SURFACE_TYPE, EGL10.EGL_PBUFFER_BIT,
                0x3040 /* EGL_RENDERABLE_TYPE */, 4 /* ES2 */, EGL10.EGL_NONE}, config, 1, count);
        if (count[0] == 0) return "has no config";
        final EGLContext c = egl.eglCreateContext(d, config[0], EGL10.EGL_NO_CONTEXT,
                new int[] {0x3098 /* EGL_CONTEXT_CLIENT_VERSION */, 2, EGL10.EGL_NONE});
        final EGLSurface s = egl.eglCreatePbufferSurface(d, config[0],
                new int[] {EGL10.EGL_WIDTH, 32, EGL10.EGL_HEIGHT, 32, EGL10.EGL_NONE});
        final boolean current = egl.eglMakeCurrent(d, s, s, c);
        final String version = android.opengl.GLES20.glGetString(android.opengl.GLES20.GL_VERSION);
        egl.eglMakeCurrent(d, EGL10.EGL_NO_SURFACE, EGL10.EGL_NO_SURFACE, EGL10.EGL_NO_CONTEXT);
        egl.eglDestroySurface(d, s);
        egl.eglDestroyContext(d, c);
        egl.eglTerminate(d);
        return "done: " + current + ", " + version;
    }

    final class Face extends View {
        private final int n;
        private int draws;

        Face(Context c, int n) {
            super(c);
            this.n = n;
        }

        @Override protected void onDraw(Canvas c) {
            c.drawColor(0xFF208040);
            if (++draws < 20) {
                postInvalidateDelayed(20);
            } else if (draws == 20) {
                Log.i("acl", "AGAIN: window " + n + " drew 20 frames");
                finish();
            }
        }
    }
}
