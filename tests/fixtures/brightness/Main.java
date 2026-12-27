// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; Android SDK docs (WindowManager.LayoutParams
// .screenBrightness, android.hardware.Camera). No GPL-3.0 sources.
//
// An app that changes the screen's brightness: by its window's screenBrightness, and by showing a
// camera's preview, which it starts from a thread of its own as WebRTC does. Each step is logged
// with the level it should leave, of a backlight of 51 steps that was at 2; the test reads it.
package com.acl.brightness;

import android.app.Activity;
import android.graphics.SurfaceTexture;
import android.hardware.Camera;
import android.os.Bundle;
import android.os.Handler;
import android.os.HandlerThread;
import android.util.Log;
import android.view.WindowManager;
import android.widget.FrameLayout;

public class Main extends Activity {
    private final Handler handler = new Handler();
    private Handler cam;
    private Camera camera;
    private final SurfaceTexture texture = new SurfaceTexture(0);
    private int step;

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        setContentView(new FrameLayout(this));
        HandlerThread t = new HandlerThread("camera");
        t.start();
        cam = new Handler(t.getLooper());
        handler.postDelayed(this::next, 1000);
    }

    private void window(float level) {
        WindowManager.LayoutParams p = getWindow().getAttributes();
        p.screenBrightness = level;
        getWindow().setAttributes(p);
    }

    private void preview(boolean on) {
        cam.post(() -> {
            try {
                if (!on) {
                    camera.stopPreview();
                    return;
                }
                if (camera == null) camera = Camera.open(0);
                camera.setPreviewTexture(texture);
                camera.startPreview();
            } catch (Throwable e) {
                Log.e("acl", "BRIGHT: FAILED", e);
                System.exit(3);
            }
        });
    }

    private void next() {
        String is;
        switch (step++) {
            case 0: is = "start 2"; break;
            case 1: window(0.5f); is = "window 26"; break;
            case 2: window(-1f); is = "window-back 2"; break;
            case 3: preview(true); is = "preview 31"; break;
            case 4: window(1f); is = "both 51"; break;
            case 5: window(-1f); is = "preview-again 31"; break;
            case 6: preview(false); is = "preview-back 2"; break;
            case 7: preview(true); is = "slider 40"; break;       // the test sets 40 meanwhile
            case 8: preview(false); is = "slider-kept 40"; break;
            case 9: window(0f); is = "dimmest 1"; break;          // left so: the exit puts it back
            default:
                Log.i("acl", "BRIGHT: done");
                System.exit(0);
                return;
        }
        Log.i("acl", "BRIGHT: " + is);
        handler.postDelayed(this::next, 900);
    }
}
