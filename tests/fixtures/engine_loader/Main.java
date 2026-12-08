// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; Android SDK docs (Activity, SurfaceView,
// SurfaceHolder, FrameLayout, System.loadLibrary). No GPL-3.0 sources.
//
// An app laid out as a Unity player is: the Activity holds a com.unity3d.player.UnityPlayer
// (a FrameLayout of the engine's), and that holds a plain android.view.SurfaceView, which the
// engine draws GL into. The app loads only its loader library (libloader.so, which links no
// GL); the loader opens the engine library (libengine.so, which links libEGL.so and
// libGLESv2.so) with dlopen, and the engine draws on a thread of its own. The test reads
// "ENGINE:" lines.
package com.acl.engineloader;

import android.app.Activity;
import android.os.Bundle;
import android.util.Log;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import com.unity3d.player.UnityPlayer;

public class Main extends Activity {
    static {
        System.loadLibrary("loader");
    }

    static native boolean openEngine();

    static native boolean start(Surface surface, int width, int height);

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        Log.i("acl", "ENGINE: engine library " + (openEngine() ? "opened" : "not opened"));
        UnityPlayer player = new UnityPlayer(this);
        SurfaceView view = new SurfaceView(this);
        view.getHolder().addCallback(new SurfaceHolder.Callback() {
            @Override public void surfaceCreated(SurfaceHolder h) {}

            @Override public void surfaceChanged(SurfaceHolder h, int f, int w, int hh) {
                Log.i("acl", "ENGINE: surface " + w + "x" + hh + ", start "
                        + (start(h.getSurface(), w, hh) ? "ok" : "failed"));
            }

            @Override public void surfaceDestroyed(SurfaceHolder h) {}
        });
        player.addView(view);
        setContentView(player);
    }
}
