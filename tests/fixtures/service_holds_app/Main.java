// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture for tests/integration/run_service_holds_app_test.py.
// Compiled against AOSP android.jar stubs (Apache-2.0). No GPL-3.0 sources.
//
// The app's only Activity starts a Service and finishes. The Service, still started, opens a
// screen of its own a moment later; the screen finishes, then the Service stops itself. Zoom
// does this with a meeting link: its launcher finishes once ConfService is started, and
// ConfService opens the meeting screen.
//
// Logs "HOLD:" lines.
package com.acl.hold;

import android.app.Activity;
import android.app.Service;
import android.content.Intent;
import android.os.Bundle;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.util.Log;

public class Main extends Activity {
    static void log(String s) {
        Log.i("acl", "HOLD: " + s);
    }

    static Handler main() {
        return new Handler(Looper.getMainLooper());
    }

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        log("main onCreate");
        startService(new Intent(this, Hold.class));
        main().postDelayed(new Runnable() {
            @Override public void run() {
                finish();
            }
        }, 300);
    }

    @Override protected void onDestroy() {
        log("main onDestroy");
        super.onDestroy();
    }

    public static class Hold extends Service {
        @Override public int onStartCommand(Intent intent, int flags, int startId) {
            log("hold started");
            main().postDelayed(new Runnable() {
                @Override public void run() {
                    startActivity(new Intent(Hold.this, Back.class)
                            .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
                }
            }, 1500);
            return START_NOT_STICKY;
        }

        @Override public IBinder onBind(Intent intent) {
            return null;
        }

        @Override public void onDestroy() {
            log("hold onDestroy");
            super.onDestroy();
        }
    }

    public static class Back extends Activity {
        @Override protected void onResume() {
            super.onResume();
            log("back onResume");
            main().postDelayed(new Runnable() {
                @Override public void run() {
                    log("back finishing");
                    finish();
                    main().postDelayed(new Runnable() {
                        @Override public void run() {
                            log("hold stopping");
                            stopService(new Intent(Back.this, Hold.class));
                        }
                    }, 500);
                }
            }, 500);
        }
    }
}
