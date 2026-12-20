// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture. No GPL-3.0 sources.
package com.acl.permissionask;

import android.app.Activity;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;

/** Asks for permissions one request after another and logs each answer. */
public class Main extends Activity {
    private static final String P = "android.permission.";
    private static final String[][] REQUESTS = {
        {"RECORD_AUDIO"},              // the dialog is closed without an answer
        {"READ_SMS", "RECEIVE_SMS"},   // one dialog for both: denied
        {"READ_SMS"},                  // not asked again
        {"RECORD_AUDIO", "CAMERA"},    // allowed
        {"RECORD_AUDIO"},              // not asked again
        {"SEND_SMS"},                  // not in the manifest: never asked
    };
    private final Handler handler = new Handler(Looper.getMainLooper());
    private int next;
    private int ticks;

    private static void log(String s) { System.out.println("PERM: " + s); }

    // A camera that is not there, so that none of the machine's is opened: the permission is
    // looked at first, and the error tells which of the two it was.
    @SuppressWarnings("deprecation")
    private static void openCamera(String when) {
        try {
            android.hardware.Camera.open(99).release();
            log(when + " camera opened");
        } catch (RuntimeException e) {
            log(when + " camera: " + e.getMessage());
        }
    }

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        openCamera("before");
        // Counts while the user is being asked: the main thread must not wait for that.
        handler.post(new Runnable() {
            @Override public void run() {
                ticks++;
                handler.postDelayed(this, 20);
            }
        });
        ask();
    }

    private void ask() {
        String[] names = REQUESTS[next].clone();
        for (int i = 0; i < names.length; i++) names[i] = P + names[i];
        ticks = 0;
        requestPermissions(names, next + 1);
    }

    @Override public void onRequestPermissionsResult(int code, String[] names, int[] grants) {
        String s = "request " + code;
        for (int i = 0; i < names.length; i++)
            s += " " + names[i].substring(P.length()) + "=" + grants[i] + "/"
                    + checkSelfPermission(names[i]);
        log(s);
        log("ticks " + code + (ticks >= 5 ? " many" : " few"));
        if (++next < REQUESTS.length) {
            ask();
            return;
        }
        openCamera("after");
        log("PASS");
        System.exit(0);
    }
}
