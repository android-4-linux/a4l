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
        {"READ_SMS"},                  // asked once more: denied for good
        {"READ_SMS"},                  // not asked again
        {"RECORD_AUDIO", "CAMERA"},    // allowed
        {"RECORD_AUDIO"},              // not asked again
        {"SEND_SMS"},                  // not in the manifest: never asked
    };
    private final Handler handler = new Handler(Looper.getMainLooper());
    private int next;
    private int ticks;
    private int pauses;
    private int resumes;
    private int starts;
    // When the question was put, and the touches since, in ms after that.
    private long askedAt;
    private final java.util.List<Long> touches = new java.util.ArrayList<>();
    private int inQuestion;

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
        // On with no entry in the store, and nobody asked.
        log("notifications " + checkSelfPermission(P + "POST_NOTIFICATIONS") + " "
                + getSystemService(android.app.NotificationManager.class)
                        .areNotificationsEnabled());
        // Play services asks to be told when an app's permissions change, whoever changed
        // them. Told here once, of this app's own first yes.
        // The listener is not in the public API: by name, as an app with the platform's
        // classes at hand reaches it.
        try {
            final Class<?> type = Class.forName(
                    "android.content.pm.PackageManager$OnPermissionsChangedListener");
            final boolean[] told = {false};
            final Object listener = java.lang.reflect.Proxy.newProxyInstance(
                    type.getClassLoader(), new Class<?>[] {type}, (proxy, method, args) -> {
                        if (!"onPermissionsChanged".equals(method.getName()) || told[0])
                            return null;
                        told[0] = true;
                        log("told of a change "
                                + (((Integer) args[0]) == android.os.Process.myUid())
                                + " main thread " + (android.os.Looper.myLooper()
                                        == android.os.Looper.getMainLooper()));
                        return null;
                    });
            android.content.pm.PackageManager.class
                    .getMethod("addOnPermissionsChangeListener", type)
                    .invoke(getPackageManager(), listener);
        } catch (ReflectiveOperationException e) {
            log("no change listener: " + e);
        }
        // Counts while the user is being asked: the main thread must not wait for that.
        handler.post(new Runnable() {
            @Override public void run() {
                ticks++;
                getWindow().getDecorView().invalidate();  // the test's taps go by frames
                handler.postDelayed(this, 20);
            }
        });
        ask();
    }

    @Override protected void onPause() {
        super.onPause();
        pauses++;
    }

    @Override protected void onStart() {
        super.onStart();
        starts++;
    }

    @Override protected void onResume() {
        super.onResume();
        resumes++;
    }

    @Override public boolean dispatchTouchEvent(android.view.MotionEvent e) {
        if (e.getAction() == android.view.MotionEvent.ACTION_DOWN)
            touches.add(android.os.SystemClock.uptimeMillis() - askedAt);
        return super.dispatchTouchEvent(e);
    }

    // The dialog is modal for the app. It is up for 400 ms: a touch in the middle of that must
    // not come. One just before it or just after the answer may.
    private void countTouches() {
        long took = android.os.SystemClock.uptimeMillis() - askedAt;
        if (took >= 400) {
            for (long at : touches)
                if (at >= took - 300 && at <= took - 100) inQuestion++;
        }
        touches.clear();
    }

    private void ask() {
        askedAt = android.os.SystemClock.uptimeMillis();
        String[] names = REQUESTS[next].clone();
        for (int i = 0; i < names.length; i++) names[i] = P + names[i];
        ticks = 0;
        requestPermissions(names, next + 1);
    }

    @Override public void onRequestPermissionsResult(int code, String[] names, int[] grants) {
        countTouches();
        String s = "request " + code;
        for (int i = 0; i < names.length; i++)
            s += " " + names[i].substring(P.length()) + "=" + grants[i] + "/"
                    + checkSelfPermission(names[i]);
        log(s + " rationale " + shouldShowRequestPermissionRationale(names[0]));
        log("paused " + pauses + " resumed " + resumes + " at " + code);
        log("ticks " + code + (ticks >= 5 ? " many" : " few"));
        if (++next < REQUESTS.length) {
            ask();
            return;
        }
        // The user is asked again about what was denied for good, and about nothing else.
        android.content.Intent page = new android.content.Intent(
                android.provider.Settings.ACTION_APPLICATION_DETAILS_SETTINGS,
                android.net.Uri.fromParts("package", getPackageName(), null));
        log("settings page " + (page.resolveActivity(getPackageManager()) != null));
        startActivityForResult(page, 50);
    }

    @Override protected void onActivityResult(int code, int result, android.content.Intent data) {
        if (code != 50) {
            super.onActivityResult(code, result, data);
            return;
        }
        log("from settings " + result + " READ_SMS=" + checkSelfPermission(P + "READ_SMS")
                + " rationale " + shouldShowRequestPermissionRationale(P + "READ_SMS")
                + " resumed " + resumes + " started " + starts);
        openCamera("after");
        // What Play services' location service needs: an answer it can read, and the class of
        // the listener it makes for a Wi-Fi scanner that is not there.
        String scan = "there";
        try {
            Class.forName("android.net.wifi.WifiScanner$ScanListener");
        } catch (ClassNotFoundException e) {
            scan = "missing";
        }
        log("op " + ((android.app.AppOpsManager) getSystemService(APP_OPS_SERVICE)).startOpNoThrow(
                android.app.AppOpsManager.OPSTR_FINE_LOCATION, android.os.Process.myUid(),
                getPackageName(), null, null) + " scan listener " + scan);
        log("touches while asked " + inQuestion);
        // With no question open they come again.
        touches.clear();
        final long deadline = android.os.SystemClock.uptimeMillis() + 10000;
        handler.post(new Runnable() {
            @Override public void run() {
                if (touches.isEmpty() && android.os.SystemClock.uptimeMillis() < deadline) {
                    getWindow().getDecorView().invalidate();
                    handler.postDelayed(this, 16);
                    return;
                }
                log("touched after the questions " + !touches.isEmpty());
                log("PASS");
                System.exit(0);
            }
        });
    }
}
