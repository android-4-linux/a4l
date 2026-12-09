// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; LocationManager.addNmeaListener and
// OnNmeaMessageListener as the Android SDK documents them. No GPL-3.0 sources.
//
// For the location-nmea test, which replays a made-up capture with NMEA sentences between its
// fixes. Adds an NMEA listener, then asks for location updates, which run the receiver. Logs
// "NMEA: <sentence>" for each of the first ten, with "NMEA: stamp bad" for any whose time is
// not near the wall clock, then removes the listener and logs "NMEA: done".
package com.acl.nmeaapp;

import android.app.Activity;
import android.location.Location;
import android.location.LocationListener;
import android.location.LocationManager;
import android.location.OnNmeaMessageListener;
import android.os.Bundle;
import android.os.Looper;
import android.util.Log;

import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicInteger;

public class Main extends Activity {
    private static final int WANT = 10;
    private final CountDownLatch heard = new CountDownLatch(WANT);
    private final AtomicInteger count = new AtomicInteger();

    private static void log(String s) {
        Log.i("acl", "NMEA: " + s);
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        new Thread(this::run, "nmea-app").start();
    }

    private void run() {
        try {
            LocationManager lm = getSystemService(LocationManager.class);
            OnNmeaMessageListener nmea = (message, timestamp) -> {
                if (count.incrementAndGet() > WANT) return;
                log(message);
                if (Math.abs(System.currentTimeMillis() - timestamp) > 60_000) log("stamp bad");
                heard.countDown();
            };
            lm.addNmeaListener(Runnable::run, nmea);
            LocationListener fixes = (Location l) -> { };
            lm.requestLocationUpdates(LocationManager.GPS_PROVIDER, 0L, 0f, fixes,
                    Looper.getMainLooper());
            if (!heard.await(40, TimeUnit.SECONDS)) log("too few " + count.get());
            lm.removeNmeaListener(nmea);
            lm.removeUpdates(fixes);
        } catch (Throwable t) {
            log("error " + t);
        }
        log("done");
    }
}
