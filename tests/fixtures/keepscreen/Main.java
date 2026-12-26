// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; Android SDK docs (android.view.View,
// android.view.WindowManager.LayoutParams, android.app.Dialog). No GPL-3.0 sources.
//
// An app that asks for the screen to stay on, in each way Android has, and stops asking.
// Each step is logged as `KS: <name> on|off`, with what the desktop should then hold, and
// lasts STEP_MS. Nothing on the screen changes with the window's flag.
package com.acl.keepscreen;

import android.app.Activity;
import android.app.Dialog;
import android.os.Bundle;
import android.os.Handler;
import android.util.Log;
import android.view.View;
import android.view.WindowManager;
import android.widget.FrameLayout;

public class Main extends Activity {
    static final int KEEP = WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON;
    static final int STEP_MS = 1500;

    private final Handler handler = new Handler();
    private int steps;

    private void step(final String name, final boolean on, final Runnable what) {
        handler.postDelayed(new Runnable() {
            public void run() {
                what.run();
                Log.i("acl", "KS: " + name + " " + (on ? "on" : "off"));
            }
        }, 2500 + STEP_MS * steps++);
    }

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        final FrameLayout root = new FrameLayout(this);
        root.setBackgroundColor(0xFF2040A0);
        final FrameLayout box = new FrameLayout(this);
        final View video = new View(this);
        box.addView(video);
        root.addView(box);
        setContentView(root);
        final Dialog dialog = new Dialog(this);
        final View inDialog = new View(this);
        inDialog.setMinimumHeight(200);
        dialog.setContentView(inDialog);

        step("nothing-asked", false, new Runnable() { public void run() {} });
        step("window-flag", true, new Runnable() {
            public void run() { getWindow().addFlags(KEEP); }
        });
        step("window-flag-cleared", false, new Runnable() {
            public void run() { getWindow().clearFlags(KEEP); }
        });
        step("view", true, new Runnable() {
            public void run() { video.setKeepScreenOn(true); }
        });
        step("view-parent-gone", false, new Runnable() {
            public void run() { box.setVisibility(View.GONE); }
        });
        step("view-parent-back", true, new Runnable() {
            public void run() { box.setVisibility(View.VISIBLE); }
        });
        step("view-removed", false, new Runnable() {
            public void run() { box.removeView(video); }
        });
        step("dialog-flag", true, new Runnable() {
            public void run() {
                dialog.getWindow().addFlags(KEEP);
                dialog.show();
            }
        });
        step("dialog-flag-cleared", false, new Runnable() {
            public void run() { dialog.getWindow().clearFlags(KEEP); }
        });
        step("dialog-view", true, new Runnable() {
            public void run() { inDialog.setKeepScreenOn(true); }
        });
        step("dialog-dismissed", false, new Runnable() {
            public void run() { dialog.dismiss(); }
        });
        step("window-flag-again", true, new Runnable() {
            public void run() { getWindow().addFlags(KEEP); }
        });
        handler.postDelayed(new Runnable() {
            public void run() {
                Log.i("acl", "KS: done");
                System.exit(0);
            }
        }, 2500 + STEP_MS * steps);
    }
}
