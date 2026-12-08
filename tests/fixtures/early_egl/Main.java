// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; Android SDK docs (Activity, View, Canvas,
// System.loadLibrary). No GPL-3.0 sources.
//
// An app built of views whose native code asks for the default EGL display during onCreate,
// before its window exists, as WebView's GL setup does when an app makes a WebView there.
// a4l then makes a GL session in place, with a window of its own, and the view tree is drawn
// to another. The library (early_egl.c) only gets and initializes the display; the views do
// the drawing. Each draw is logged, so the test can tell the window is on screen.
package com.acl.earlyegl;

import android.app.Activity;
import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Color;
import android.os.Bundle;
import android.util.Log;
import android.view.View;

public class Main extends Activity {
    static {
        System.loadLibrary("earlyegl");
    }

    static native boolean initDisplay();

    private static final String TAG = "EARLYEGL";

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        Log.i(TAG, "display " + (initDisplay() ? "ok" : "failed"));
        setContentView(new Face(this));
    }

    static final class Face extends View {
        private int draws;

        Face(Context c) {
            super(c);
        }

        @Override
        protected void onDraw(Canvas c) {
            c.drawColor(Color.rgb(0x20, 0x80, 0x40));
            if (++draws <= 3) Log.i(TAG, "drawn " + draws);
            if (draws < 30) postInvalidateDelayed(50);
        }
    }
}
