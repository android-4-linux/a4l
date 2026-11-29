// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; android.os.Handler as the Android SDK documents it. No
// GPL-3.0 sources.
//
// For the slow-main test: two runnables on the main thread, one that takes 300 ms (Sleepy) and
// one that takes none (Quick), then "SM: done" and exit. ACL_SLOW_MAIN=100 should name the
// first and not the second.
package com.acl.slowmain;

import android.app.Activity;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.view.View;

public class Main extends Activity {
    static class Sleepy implements Runnable {
        @Override public void run() {
            try {
                Thread.sleep(300);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            }
        }
    }

    static class Quick implements Runnable {
        @Override public void run() {}
    }

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        setContentView(new View(this));
        final Handler h = new Handler(Looper.getMainLooper());
        h.postDelayed(new Sleepy(), 1000);
        h.postDelayed(new Quick(), 1500);
        h.postDelayed(() -> {
            Log.i("acl", "SM: done");
            System.exit(0);
        }, 2000);
    }
}
