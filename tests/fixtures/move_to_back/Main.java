// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; Android SDK docs (android.app.Activity
// moveTaskToBack and its lifecycle, android.opengl.GLSurfaceView, android.view.View).
// No GPL-3.0 sources.
//
// An app that steps aside by itself, as a game does on Back at its first screen: 1.5 s
// after it is first resumed it calls moveTaskToBack. It logs each lifecycle call, what its
// surface is told and how many frames it has drawn, as `MTB: ...` lines. Resumed a second
// time it draws for 1.5 s more, logs its totals and exits.
//
// With ACL_TEST_MTB=views its window is a View that draws itself each frame; otherwise a
// GLSurfaceView.
package com.acl.movetoback;

import android.app.Activity;
import android.graphics.Canvas;
import android.opengl.GLES20;
import android.opengl.GLSurfaceView;
import android.os.Bundle;
import android.os.Handler;
import android.util.Log;
import android.view.SurfaceHolder;
import android.view.View;
import android.widget.FrameLayout;

import javax.microedition.khronos.egl.EGLConfig;
import javax.microedition.khronos.opengles.GL10;

public class Main extends Activity {
    static final String TAG = "acl";
    private volatile int frames, created, destroyed;
    private int resumes, framesAtResume;
    private Handler h;

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        h = new Handler(getMainLooper());
        if ("views".equals(System.getenv("ACL_TEST_MTB"))) {
            setContentView(new View(this) {
                @Override protected void onDraw(Canvas c) {
                    c.drawColor(0xff205080 + (frames & 0xff));
                    frames++;
                    postInvalidateOnAnimation();
                }
            });
            return;
        }
        final FrameLayout root = new FrameLayout(this);
        final GLSurfaceView view = new GLSurfaceView(this);
        view.setEGLContextClientVersion(2);
        view.setRenderer(new GLSurfaceView.Renderer() {
            public void onSurfaceCreated(GL10 gl, EGLConfig c) {}
            public void onSurfaceChanged(GL10 gl, int w, int hh) {
                GLES20.glViewport(0, 0, w, hh);
            }
            public void onDrawFrame(GL10 gl) {
                GLES20.glClearColor(0.1f, 0.4f, 0.7f, 1f);
                GLES20.glClear(GLES20.GL_COLOR_BUFFER_BIT);
                frames++;
            }
        });
        view.getHolder().addCallback(new SurfaceHolder.Callback() {
            public void surfaceCreated(SurfaceHolder s) {
                created++;
                Log.i(TAG, "MTB: surfaceCreated " + created);
            }
            public void surfaceChanged(SurfaceHolder s, int f, int w, int hh) {}
            public void surfaceDestroyed(SurfaceHolder s) {
                destroyed++;
                Log.i(TAG, "MTB: surfaceDestroyed " + destroyed);
            }
        });
        root.addView(view, new FrameLayout.LayoutParams(-1, -1));
        setContentView(root);
    }

    @Override
    protected void onRestart() {
        super.onRestart();
        Log.i(TAG, "MTB: onRestart frames " + frames);
    }

    @Override
    protected void onStart() {
        super.onStart();
        Log.i(TAG, "MTB: onStart");
    }

    @Override
    protected void onResume() {
        super.onResume();
        resumes++;
        framesAtResume = frames;
        Log.i(TAG, "MTB: onResume " + resumes);
        if (resumes == 1) {
            h.postDelayed(new Runnable() {
                public void run() {
                    final int had = frames;
                    Log.i(TAG, "MTB: moveTaskToBack " + moveTaskToBack(true) + " frames " + had);
                }
            }, 1500);
        } else if (resumes == 2) {
            h.postDelayed(new Runnable() {
                public void run() {
                    Log.i(TAG, "MTB: done frames " + frames + " since " + (frames - framesAtResume)
                            + " created " + created + " destroyed " + destroyed);
                    System.exit(0);
                }
            }, 1500);
        }
    }

    @Override
    protected void onPause() {
        super.onPause();
        Log.i(TAG, "MTB: onPause");
    }

    @Override
    protected void onStop() {
        super.onStop();
        Log.i(TAG, "MTB: onStop frames " + frames);
    }
}
