// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture for tests/integration/run_late_start_test.py.
// Compiled against AOSP android.jar stubs (Apache-2.0). No GPL-3.0 sources.
//
// Each Activity finishes itself, and once it is destroyed another thread starts the next one
// a moment later, as Microsoft Teams does between its welcome and sign-in screens. The second
// gap ends later than one second after the first began, so a wait that is not begun anew for
// it ends the app too early.
//
// Logs "LATE:" lines.
package com.acl.late;

import android.app.Activity;
import android.content.Context;
import android.content.Intent;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;

public class Main extends Activity {
    String name() {
        return "main";
    }

    Class<?> next() {
        return Next.class;
    }

    @Override protected void onResume() {
        super.onResume();
        Log.i("acl", "LATE: " + name() + " onResume");
        new Handler(Looper.getMainLooper()).postDelayed(new Runnable() {
            @Override public void run() {
                finish();
            }
        }, 200);
    }

    @Override protected void onDestroy() {
        Log.i("acl", "LATE: " + name() + " onDestroy");
        super.onDestroy();
        final Class<?> next = next();
        if (next == null) return;
        final Context app = getApplicationContext();
        new Thread(new Runnable() {
            @Override public void run() {
                try {
                    Thread.sleep(500);
                } catch (InterruptedException e) {
                    return;
                }
                app.startActivity(new Intent(app, next).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
            }
        }).start();
    }

    public static class Next extends Main {
        @Override String name() {
            return "next";
        }

        @Override Class<?> next() {
            return Last.class;
        }
    }

    public static class Last extends Main {
        @Override String name() {
            return "last";
        }

        @Override Class<?> next() {
            return null;
        }
    }
}
