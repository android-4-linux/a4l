// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture for tests/integration/run_clear_task_hop_test.py.
// Compiled against AOSP android.jar stubs (Apache-2.0). No GPL-3.0 sources.
//
// A setup screen started with FLAG_ACTIVITY_NEW_TASK | FLAG_ACTIVITY_CLEAR_TASK finds it has
// nothing to show: from its own onCreate it starts the home screen and finishes. The task's
// earlier screens must be cleared, and the home screen kept. Teams' setup screen does this
// once an account has been set up.
//
// Logs "CLEARHOP:" lines. Home logs "home alive" 1.5 s after it is resumed, then finishes.
package com.acl.clearhop;

import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;

public class Main extends Activity {
    static void log(String s) {
        Log.i("acl", "CLEARHOP: " + s);
    }

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        log("main onCreate");
        new Handler(Looper.getMainLooper()).postDelayed(new Runnable() {
            @Override public void run() {
                startActivity(new Intent(Main.this, Setup.class).addFlags(
                        Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_CLEAR_TASK));
            }
        }, 300);
    }

    @Override protected void onDestroy() {
        log("main onDestroy");
        super.onDestroy();
    }

    public static class Setup extends Activity {
        @Override protected void onCreate(Bundle b) {
            super.onCreate(b);
            log("setup onCreate");
            startActivity(new Intent(this, Home.class));
            finish();
        }

        @Override protected void onDestroy() {
            log("setup onDestroy");
            super.onDestroy();
        }
    }

    public static class Home extends Activity {
        private boolean mAlive;

        @Override protected void onResume() {
            super.onResume();
            log("home onResume");
            new Handler(Looper.getMainLooper()).postDelayed(new Runnable() {
                @Override public void run() {
                    if (isDestroyed()) return;
                    mAlive = true;
                    log("home alive");
                    finish();
                }
            }, 1500);
        }

        @Override protected void onDestroy() {
            log(mAlive ? "home onDestroy after alive" : "home onDestroy before alive");
            super.onDestroy();
        }
    }
}
