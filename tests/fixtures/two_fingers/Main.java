// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; MotionEvent, ScaleGestureDetector and touch splitting
// as the Android SDK documents them. No GPL-3.0 sources.
//
// Gestures of two fingers, which the test makes with ACL_TEST_PINCH, one after the other: a
// pinch over the Activity's view, one over a Dialog, and one whose fingers are on two views
// side by side, each of which gets its own finger. The fingers turn by 30 degrees as they
// spread. And the device is one that tells fingers apart: Google Maps turns its map only on
// such a one. Logs "TF: <case> ok" or "TF: <case> FAIL
// <why>" for each, then "TF: done".
package com.acl.twofingers;

import android.app.Activity;
import android.app.Dialog;
import android.content.Context;
import android.content.pm.PackageManager;
import android.graphics.Color;
import android.os.Bundle;
import android.util.Log;
import android.view.InputDevice;
import android.view.MotionEvent;
import android.view.ScaleGestureDetector;
import android.view.View;
import android.view.Window;
import android.widget.LinearLayout;

public class Main extends Activity {
    static void log(String s) {
        Log.i("acl", "TF: " + s);
    }

    /** A view that follows one pinch, and runs `next` when its last finger lifts. */
    static class Pinched extends View {
        final String name;
        final Runnable next;
        final StringBuilder actions = new StringBuilder();
        final ScaleGestureDetector detector;
        float scale = 1;
        double from, turned;
        boolean touchscreen = true, ids = true, device = true;

        Pinched(Context c, String name, Runnable next) {
            super(c);
            this.name = name;
            this.next = next;
            setBackgroundColor(Color.LTGRAY);
            detector = new ScaleGestureDetector(c,
                    new ScaleGestureDetector.SimpleOnScaleGestureListener() {
                @Override public boolean onScale(ScaleGestureDetector d) {
                    scale *= d.getScaleFactor();
                    return true;
                }
            });
        }

        @Override
        public boolean onTouchEvent(MotionEvent e) {
            final int action = e.getActionMasked();
            if (action != MotionEvent.ACTION_MOVE) {
                if (action == MotionEvent.ACTION_DOWN) actions.setLength(0);
                actions.append(action).append('/').append(e.getActionIndex()).append('/')
                        .append(e.getPointerCount()).append(' ');
            }
            touchscreen &= e.getSource() == InputDevice.SOURCE_TOUCHSCREEN;
            // From a device of the list, which a game engine makes its touch input from.
            final InputDevice by = e.getDevice();
            device &= by != null && by.supportsSource(InputDevice.SOURCE_TOUCHSCREEN)
                    && by.getMotionRange(MotionEvent.AXIS_X).getMax() > 100
                    && listed(by.getId())
                    && e.getToolType(0) == MotionEvent.TOOL_TYPE_FINGER;
            // The finger that stays keeps its id when the first lifts.
            ids &= e.getPointerCount() == 2
                    ? e.getPointerId(0) == 0 && e.getPointerId(1) == 1
                    : e.getPointerId(0) == (action == MotionEvent.ACTION_UP ? 1 : 0);
            detector.onTouchEvent(e);
            if (e.getPointerCount() == 2) {
                final double angle = Math.toDegrees(Math.atan2(e.getY(1) - e.getY(0),
                        e.getX(1) - e.getX(0)));
                if (action == MotionEvent.ACTION_POINTER_DOWN) from = angle;
                turned = angle - from;
            }
            if (action != MotionEvent.ACTION_UP) return true;
            // Down, a second finger, the first one up, and the last.
            final boolean ok = actions.toString().equals("0/0/1 5/1/2 6/0/2 1/0/1 ")
                    && scale > 1.5f && Math.abs(turned - 30) < 1 && touchscreen && ids
                    && device;
            log(name + (ok ? " ok" : " FAIL actions=" + actions + "scale=" + scale
                    + " turned=" + turned + " touchscreen=" + touchscreen + " ids=" + ids
                    + " device=" + device));
            post(next);
            return true;
        }
    }

    static boolean listed(int id) {
        for (int i : InputDevice.getDeviceIds()) if (i == id) return true;
        return false;
    }

    /** A view that takes one finger. */
    static class Half extends View {
        int downs, ups, most;
        final Runnable lifted;

        Half(Context c, int color, Runnable lifted) {
            super(c);
            this.lifted = lifted;
            setBackgroundColor(color);
        }

        @Override
        public boolean onTouchEvent(MotionEvent e) {
            most = Math.max(most, e.getPointerCount());
            if (e.getActionMasked() == MotionEvent.ACTION_DOWN) downs++;
            if (e.getActionMasked() == MotionEvent.ACTION_UP) {
                ups++;
                post(lifted);
            }
            return true;
        }
    }

    Half left, right;

    void overDialog() {
        final Dialog d = new Dialog(this, android.R.style.Theme_Black_NoTitleBar_Fullscreen);
        d.requestWindowFeature(Window.FEATURE_NO_TITLE);
        d.setContentView(new Pinched(this, "dialog", () -> {
            d.dismiss();
            overTwoViews();
        }));
        d.show();
    }

    void overTwoViews() {
        final Runnable lifted = () -> {
            if (left.ups + right.ups < 2) return;
            final boolean ok = left.downs == 1 && right.downs == 1 && left.most == 1
                    && right.most == 1;
            log("two-views" + (ok ? " ok" : " FAIL left " + left.downs + " downs, " + left.most
                    + " fingers; right " + right.downs + " downs, " + right.most + " fingers"));
            log("done");
            System.exit(0);
        };
        left = new Half(this, Color.RED, lifted);
        right = new Half(this, Color.BLUE, lifted);
        final LinearLayout row = new LinearLayout(this);
        row.addView(left, new LinearLayout.LayoutParams(0, -1, 1));
        row.addView(right, new LinearLayout.LayoutParams(0, -1, 1));
        setContentView(row);
    }

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        final PackageManager pm = getPackageManager();
        final boolean apart = pm.hasSystemFeature(PackageManager.FEATURE_TOUCHSCREEN)
                && pm.hasSystemFeature(PackageManager.FEATURE_TOUCHSCREEN_MULTITOUCH)
                && pm.hasSystemFeature(PackageManager.FEATURE_TOUCHSCREEN_MULTITOUCH_DISTINCT)
                && pm.hasSystemFeature(PackageManager.FEATURE_TOUCHSCREEN_MULTITOUCH_JAZZHAND);
        log("features" + (apart ? " ok" : " FAIL the fingers are not told apart"));
        setContentView(new Pinched(this, "activity", this::overDialog));
    }
}
