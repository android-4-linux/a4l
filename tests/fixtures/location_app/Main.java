// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; android.location.LocationManager, LocationRequest and
// GnssStatus as the Android SDK documents them. No GPL-3.0 sources.
//
// For the location-app test, which runs it against a stand-in gpsd that gives satellites but no
// fix for the first 4 s of each connection, then fixes. In order:
//   1. getCurrentLocation with a 1 s duration answers null when the duration ends.
//   2. getCurrentLocation is cancelled; a4l must drop the request, so with nothing else asked
//      for the source stops (a GNSS status callback hears it stop).
//   3. getCurrentLocation with the default duration answers with the first fix.
// With nothing else asked for, the source stops after each of the first two. A GNSS status
// callback, registered first, logs the satellites of the first report that has any, and the
// order of start, stop and first-fix events. Logs "LOC: <name> ..." lines and
// "LOC: done".
package com.acl.locapp;

import android.app.Activity;
import android.location.GnssStatus;
import android.location.Location;
import android.location.LocationManager;
import android.location.LocationRequest;
import android.os.Bundle;
import android.os.CancellationSignal;
import android.os.HandlerThread;
import android.os.SystemClock;
import android.util.Log;

import java.util.concurrent.CountDownLatch;
import java.util.concurrent.Executor;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicReference;

public class Main extends Activity {
    private static void log(String s) {
        Log.i("acl", "LOC: " + s);
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        new Thread(this::run, "location-app").start();
    }

    private void run() {
        try {
            check();
        } catch (Throwable t) {
            log("error " + t);
        }
        log("done");
    }

    private void check() throws InterruptedException {
        final LocationManager lm = getSystemService(LocationManager.class);
        final String gps = LocationManager.GPS_PROVIDER;
        final HandlerThread ht = new HandlerThread("location-callbacks");
        ht.start();
        final android.os.Handler h = new android.os.Handler(ht.getLooper());
        final Executor ex = h::post;

        final StringBuffer events = new StringBuffer();
        final AtomicReference<String> sats = new AtomicReference<>();
        final GnssStatus.Callback status = new GnssStatus.Callback() {
            @Override public void onStarted() {
                events.append("started ");
            }
            @Override public void onStopped() {
                events.append("stopped ");
            }
            @Override public void onFirstFix(int ttffMillis) {
                events.append("first-fix ");
            }
            @Override public void onSatelliteStatusChanged(GnssStatus s) {
                if (s.getSatelliteCount() == 0 || sats.get() != null) return;
                StringBuilder b = new StringBuilder();
                for (int i = 0; i < s.getSatelliteCount(); i++) {
                    b.append(s.getConstellationType(i)).append('/').append(s.getSvid(i))
                            .append(s.usedInFix(i) ? "*" : "");
                    if (s.hasCarrierFrequencyHz(i)) {
                        b.append(String.format(java.util.Locale.ROOT, "@%.2f",
                                s.getCarrierFrequencyHz(i) / 1e6));
                    }
                    b.append(' ');
                }
                b.append("cn0=").append(s.getCn0DbHz(0));
                sats.compareAndSet(null, b.toString());
            }
        };
        lm.registerGnssStatusCallback(ex, status);

        // 1. A short request with no fix to give: null when its duration ends.
        final CountDownLatch first = new CountDownLatch(1);
        final AtomicReference<String> firstAnswer = new AtomicReference<>("none");
        final long t0 = SystemClock.elapsedRealtime();
        final long[] firstAt = {0};
        lm.getCurrentLocation(gps, new LocationRequest.Builder(0).setDurationMillis(1000).build(),
                null, ex, l -> {
                    firstAt[0] = SystemClock.elapsedRealtime() - t0;
                    firstAnswer.set(l == null ? "null" : "a location");
                    first.countDown();
                });
        if (!first.await(10, TimeUnit.SECONDS)) {
            log("timeout FAIL no answer in 10 s");
        } else if (!"null".equals(firstAnswer.get())) {
            log("timeout FAIL " + firstAnswer.get());
        } else if (firstAt[0] < 900 || firstAt[0] > 5000) {
            log("timeout FAIL null after " + firstAt[0] + " ms, not about 1000");
        } else {
            log("timeout ok");
        }

        // 2. A request cancelled: dropped, so the source stops.
        final AtomicReference<String> cancelled = new AtomicReference<>("none");
        final CancellationSignal cancel = new CancellationSignal();
        lm.getCurrentLocation(gps, cancel, ex, l -> cancelled.set("answered"));
        Thread.sleep(300);
        cancel.cancel();
        boolean stopped = false;
        for (int i = 0; i < 30 && !stopped; i++) {
            Thread.sleep(100);
            stopped = events.toString().endsWith("stopped ");
        }
        log(stopped && "none".equals(cancelled.get()) ? "cancel ok"
                : "cancel FAIL stopped=" + stopped + " consumer=" + cancelled.get());

        // 3. The default duration: the first fix.
        final CountDownLatch third = new CountDownLatch(1);
        final AtomicReference<Location> fix = new AtomicReference<>();
        lm.getCurrentLocation(gps, null, ex, l -> {
            fix.set(l);
            third.countDown();
        });
        if (!third.await(20, TimeUnit.SECONDS)) {
            log("fix FAIL no answer in 20 s");
        } else if (fix.get() == null) {
            log("fix FAIL null");
        } else {
            log("fix " + fix.get().getLatitude() + "," + fix.get().getLongitude());
        }
        Thread.sleep(300);  // the callback's first-fix event, on its own thread
        lm.unregisterGnssStatusCallback(status);
        log("sats " + sats.get());
        log("events " + events.toString().trim());
        ht.quitSafely();
    }
}
