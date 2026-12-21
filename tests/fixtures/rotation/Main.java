// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; Android SDK docs (android.app.Activity,
// android.content.pm.ActivityInfo, android.content.res.Configuration). No GPL-3.0 sources.
//
// An app that asks for an orientation. It asks for landscape in onCreate, draws the left
// third of its view in one color and the rest in another, and logs what it is told as
// `RT: ...`. 1.5 s after it is told it is landscape it asks for reverse landscape, 1.5 s
// later for portrait, and it exits 1.5 s after it is told it is portrait, or after 20 s.
package com.acl.rotation;

import android.app.Activity;
import android.content.Context;
import android.content.pm.ActivityInfo;
import android.content.res.Configuration;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.os.Bundle;
import android.os.Handler;
import android.util.Log;
import android.view.View;
import android.widget.FrameLayout;

public class Main extends Activity {
    static final String TAG = "acl";
    static final int LEFT = 0xFFE02020, REST = 0xFF20A040;
    private Handler handler;
    private boolean landscape, portrait;

    final class Bands extends View {
        private final Paint paint = new Paint();
        Bands(Context c) { super(c); }
        @Override protected void onSizeChanged(int w, int h, int ow, int oh) {
            Log.i(TAG, "RT: size " + w + "x" + h);
        }
        @Override protected void onDraw(Canvas canvas) {
            canvas.drawColor(REST);
            paint.setColor(LEFT);
            canvas.drawRect(0, 0, getWidth() / 3f, getHeight(), paint);
        }
    }

    private void finishRun(String why) {
        Log.i(TAG, "RT: done (" + why + ")");
        System.exit(0);
    }

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        handler = new Handler(getMainLooper());
        setRequestedOrientation(ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE);
        Log.i(TAG, "RT: created, asked for " + getRequestedOrientation());
        final FrameLayout root = new FrameLayout(this);
        root.addView(new Bands(this), new FrameLayout.LayoutParams(-1, -1));
        setContentView(root);
        handler.postDelayed(new Runnable() {
            public void run() { finishRun("timeout"); }
        }, 20000);
    }

    @Override
    public void onConfigurationChanged(Configuration c) {
        super.onConfigurationChanged(c);
        Log.i(TAG, "RT: configuration " + c.screenWidthDp + "x" + c.screenHeightDp
                + " orientation " + c.orientation);
        if (c.orientation == Configuration.ORIENTATION_LANDSCAPE && !landscape) {
            landscape = true;
            Log.i(TAG, "RT: landscape");
            handler.postDelayed(new Runnable() {
                public void run() {
                    setRequestedOrientation(ActivityInfo.SCREEN_ORIENTATION_REVERSE_LANDSCAPE);
                    Log.i(TAG, "RT: reverse, asked for " + getRequestedOrientation());
                }
            }, 1500);
            handler.postDelayed(new Runnable() {
                public void run() {
                    setRequestedOrientation(ActivityInfo.SCREEN_ORIENTATION_PORTRAIT);
                    Log.i(TAG, "RT: upright, asked for " + getRequestedOrientation());
                }
            }, 3000);
        } else if (c.orientation == Configuration.ORIENTATION_PORTRAIT && landscape && !portrait) {
            portrait = true;
            Log.i(TAG, "RT: portrait");
            handler.postDelayed(new Runnable() {
                public void run() { finishRun("back upright"); }
            }, 1500);
        }
    }
}
