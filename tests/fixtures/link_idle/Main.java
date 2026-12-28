// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture for tests/integration/run_link_idle_test.py.
// Compiled against AOSP android.jar stubs (Apache-2.0). No GPL-3.0 sources.
//
// One app as two packages, both in the background. LINK_ROLE says what this one does:
//   serve   nothing: its Service is there for the other to bind
//   once    binds the other's Service and lets it go as soon as it has it
//   hold    binds it and lets it go after HOLD_MS
//   late    its main thread is busy from before it is found unused until HOLD_MS
//   front   starts its own Service, which is in the foreground for HOLD_MS
package com.acl.linkidle;

import android.app.Application;
import android.app.Notification;
import android.app.Service;
import android.content.ComponentName;
import android.content.Intent;
import android.content.ServiceConnection;
import android.os.Binder;
import android.os.Handler;
import android.os.IBinder;

public class Main extends Application {
    static final long HOLD_MS = Long.parseLong(System.getenv("HOLD_MS"));

    static void say(String s) { System.err.println("LINKIDLE: " + s); }

    @Override public void onCreate() {
        super.onCreate();
        final String role = System.getenv("LINK_ROLE");
        say("up as " + role);
        if ("late".equals(role)) {
            new Handler().post(() -> {
                say("busy");
                android.os.SystemClock.sleep(HOLD_MS);
                say("free");
            });
        } else if ("front".equals(role)) {
            startService(new Intent(this, Served.class));
        } else if ("once".equals(role) || "hold".equals(role)) {
            final long hold = "hold".equals(role) ? HOLD_MS : 0;
            Intent i = new Intent().setClassName("com.acl.linkidle.serve",
                    "com.acl.linkidle.Main$Served");
            boolean ok = bindService(i, new ServiceConnection() {
                @Override public void onServiceConnected(ComponentName n, IBinder b) {
                    say("bound");
                    new Handler().postDelayed(() -> {
                        unbindService(this);
                        say("let go");
                    }, hold);
                }
                @Override public void onServiceDisconnected(ComponentName n) {
                    say("disconnected");
                }
            }, BIND_AUTO_CREATE);
            if (!ok) say("bindService refused");
        }
    }

    public static class Served extends Service {
        @Override public IBinder onBind(Intent i) { return new Binder(); }

        @Override public int onStartCommand(Intent i, int flags, int id) {
            startForeground(1, new Notification());
            say("in front");
            // Out of the foreground and still started: that alone keeps no app.
            new Handler().postDelayed(() -> {
                stopForeground(true);
                say("let go");
            }, HOLD_MS);
            return START_NOT_STICKY;
        }
    }
}
