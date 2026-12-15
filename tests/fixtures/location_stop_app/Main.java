// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; LocationManager as the Android SDK documents it. No
// GPL-3.0 sources.
//
// For the location-stop-app test: listens for locations until one comes, stops listening, waits
// a little, and does the same twice more. Logs "STOP: fix <n>" for each and "STOP: done".
package com.acl.locstop;

import android.app.Activity;
import android.location.Location;
import android.location.LocationListener;
import android.location.LocationManager;
import android.os.Bundle;
import android.os.Looper;
import android.util.Log;

import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;

public class Main extends Activity {
    private static void log(String s) {
        Log.i("acl", "STOP: " + s);
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        new Thread(this::run, "location-stop").start();
    }

    private void run() {
        try {
            final LocationManager lm = getSystemService(LocationManager.class);
            for (int i = 1; i <= 3; i++) {
                final CountDownLatch fix = new CountDownLatch(1);
                final LocationListener listener = (Location l) -> fix.countDown();
                lm.requestLocationUpdates(LocationManager.GPS_PROVIDER, 0L, 0f, listener,
                        Looper.getMainLooper());
                log((fix.await(15, TimeUnit.SECONDS) ? "fix " : "no fix ") + i);
                lm.removeUpdates(listener);
                Thread.sleep(1500);
            }
        } catch (Throwable t) {
            log("error " + t);
        }
        log("done");
        runOnUiThread(this::finish);
    }
}
