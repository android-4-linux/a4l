// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; android.view.View as the Android SDK documents it. No
// GPL-3.0 sources.
//
// For the idle-gate test: a view filled with one color, still at first. It changes the color
// once, at CHANGE_MS, then animates from ANIMATE_MS for a second the way a spinner does,
// asking for the next frame from onDraw (postInvalidateOnAnimation) while drawing the same
// color, and is still again after. a4l should skip the frames of the still screen, and draw
// every frame the view asks for, though each looks the same. Logs when its first still spell
// starts and ends ("IG: still <from> <to>", UTC milliseconds of the day, the clock of
// WAYLAND_DEBUG's timestamps), "IG: animated draws=<n>" and "IG: done" at END_MS, and exits.
package com.acl.idlegate;

import android.app.Activity;
import android.graphics.Canvas;
import android.graphics.Color;
import android.os.Bundle;
import android.os.SystemClock;
import android.util.Log;
import android.view.View;

public class Main extends Activity {
    static final long STILL_MS = 600, CHANGE_MS = 1500, ANIMATE_MS = 2000,
            ANIMATE_FOR_MS = 1000, END_MS = 3500;
    long stillFrom;

    static long msOfDay() {
        return System.currentTimeMillis() % 86_400_000L;
    }

    static class Fill extends View {
        int color = Color.RED;
        long animateUntil;
        int animatedDraws;

        Fill(Activity a) {
            super(a);
        }

        @Override
        protected void onDraw(Canvas c) {
            c.drawColor(color);
            if (SystemClock.uptimeMillis() < animateUntil) {
                animatedDraws++;
                postInvalidateOnAnimation();
            }
        }
    }

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        final Fill v = new Fill(this);
        setContentView(v);
        v.postDelayed(() -> stillFrom = msOfDay(), STILL_MS);
        v.postDelayed(() -> {
            Log.i("acl", "IG: still " + stillFrom + " " + msOfDay());
            v.color = Color.BLUE;
            v.invalidate();
        }, CHANGE_MS);
        v.postDelayed(() -> {
            v.animateUntil = SystemClock.uptimeMillis() + ANIMATE_FOR_MS;
            v.invalidate();
        }, ANIMATE_MS);
        v.postDelayed(() -> {
            Log.i("acl", "IG: animated draws=" + v.animatedDraws);
            Log.i("acl", "IG: done");
            System.exit(0);
        }, END_MS);
    }
}
