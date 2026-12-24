// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; Android SDK docs (Activity.onKeyDown,
// Activity.onKeyUp, KeyEvent.KEYCODE_BACK, Activity.onBackPressed). No GPL-3.0 sources.
//
// Back as an app sees it. Android gives Back to the Activity as a key first; an app that
// returns true from onKeyDown and onKeyUp keeps it, as a game does, and only a key the app
// leaves alone reaches onBackPressed and finishes the Activity. The fixture takes the first
// Back and leaves the second, and logs each step.
//
// An app whose manifest has android:enableOnBackInvokedCallback gets no key: Back runs the
// OnBackInvokedCallback it registered, or the Activity's own, which finishes it. The fixture
// registers one where the framework takes it, and takes it back after the first Back.
package com.acl.backkey;

import android.app.Activity;
import android.os.Bundle;
import android.util.Log;
import android.view.KeyEvent;
import android.view.View;

public class Main extends Activity {
    private int taken;
    private boolean pressed;

    static void log(String s) {
        Log.i("acl", "BACKKEY: " + s);
    }

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        final View v = new View(this);
        v.setBackgroundColor(0xFF203040);
        setContentView(v);
        final android.window.OnBackInvokedDispatcher d = getOnBackInvokedDispatcher();
        d.registerOnBackInvokedCallback(android.window.OnBackInvokedDispatcher.PRIORITY_DEFAULT,
                new android.window.OnBackInvokedCallback() {
                    @Override public void onBackInvoked() {
                        log("callback invoked finishing=" + isFinishing());
                        d.unregisterOnBackInvokedCallback(this);
                    }
                });
        log("created");
    }

    @Override
    public boolean onKeyDown(int keyCode, KeyEvent event) {
        if (keyCode == KeyEvent.KEYCODE_BACK && taken == 0) {
            log("down taken");
            return true;
        }
        return super.onKeyDown(keyCode, event);
    }

    @Override
    public boolean onKeyUp(int keyCode, KeyEvent event) {
        if (keyCode == KeyEvent.KEYCODE_BACK && taken == 0) {
            taken = 1;
            log("up taken finishing=" + isFinishing() + " pressed=" + pressed);
            return true;
        }
        return super.onKeyUp(keyCode, event);
    }

    @Override
    public void onBackPressed() {
        pressed = true;
        log("onBackPressed taken=" + taken);
        super.onBackPressed();
    }

    @Override
    protected void onDestroy() {
        log("destroyed taken=" + taken + " pressed=" + pressed);
        log("done");
        super.onDestroy();
    }
}
