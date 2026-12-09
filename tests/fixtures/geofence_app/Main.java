// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; LocationManager.addProximityAlert and
// removeProximityAlert as the Android SDK documents them. No GPL-3.0 sources.
//
// For the location-geofence test, which replays a made-up track that starts 300 m north of
// (10, 20), comes to it, and goes 300 m north again. Three proximity alerts, 50 m around it:
//   fence1 never expires: it must hear one enter and then one exit;
//   fence2 expires 1 ms after it is set: it must hear nothing;
//   fence3 is removed at once: it must hear nothing.
// Logs "FENCE: <name> enter|exit" for each broadcast, then "FENCE: done".
package com.acl.fenceapp;

import android.app.Activity;
import android.app.PendingIntent;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.location.LocationManager;
import android.os.Bundle;
import android.util.Log;

import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;

public class Main extends Activity {
    private static final double LAT = 10.0, LON = 20.0;
    private static final float RADIUS_M = 50f;
    private final CountDownLatch exited = new CountDownLatch(1);

    private static void log(String s) {
        Log.i("acl", "FENCE: " + s);
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        new Thread(this::run, "geofence-app").start();
    }

    private PendingIntent fence(final String name) {
        final String action = getPackageName() + "." + name;
        registerReceiver(new BroadcastReceiver() {
            @Override public void onReceive(Context c, Intent i) {
                if (!i.hasExtra(LocationManager.KEY_PROXIMITY_ENTERING)) return;
                boolean in = i.getBooleanExtra(LocationManager.KEY_PROXIMITY_ENTERING, false);
                log(name + (in ? " enter" : " exit"));
                if (!in && name.equals("fence1")) exited.countDown();
            }
        }, new IntentFilter(action));
        return PendingIntent.getBroadcast(this, 0, new Intent(action).setPackage(getPackageName()),
                PendingIntent.FLAG_MUTABLE | PendingIntent.FLAG_UPDATE_CURRENT);
    }

    private void run() {
        try {
            LocationManager lm = getSystemService(LocationManager.class);
            lm.addProximityAlert(LAT, LON, RADIUS_M, -1, fence("fence1"));
            lm.addProximityAlert(LAT, LON, RADIUS_M, 1, fence("fence2"));
            PendingIntent three = fence("fence3");
            lm.addProximityAlert(LAT, LON, RADIUS_M, -1, three);
            lm.removeProximityAlert(three);
            if (!exited.await(40, TimeUnit.SECONDS)) log("no exit");
            Thread.sleep(500);  // a late broadcast for fence2 or fence3 would show here
        } catch (Throwable t) {
            log("error " + t);
        }
        log("done");
    }
}
