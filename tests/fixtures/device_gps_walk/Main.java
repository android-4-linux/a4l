// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test app; Android public API usage. No GPL-3.0 sources.
//
// A walk-around check of a satellite receiver, for a device with no computer beside it.
// Built by tools/build-fixture-apk.py; what to look for is in docs/device-checks.md.
package com.acl.gpswalk;

import android.app.Activity;
import android.graphics.Color;
import android.location.GnssStatus;
import android.location.Location;
import android.location.LocationListener;
import android.location.LocationManager;
import android.location.OnNmeaMessageListener;
import android.os.Bundle;
import android.os.Handler;
import android.os.SystemClock;
import android.util.Log;
import android.view.WindowManager;
import android.widget.TextView;

// A walk-around GPS test. Asks for precise location and shows what arrives: the receiver's
// sentences, satellites seen and used, the time to the first fix, each fix's accuracy, and
// how far the phone has moved from the first fix. No coordinate is shown or logged.
public class Main extends Activity {
    TextView view;
    LocationManager lm;
    Handler h;
    final long begin = SystemClock.elapsedRealtime();
    int nmea, inView, used, fixes, statusChanges;
    float bestSignal, accuracy = -1, speed, moved, farthest;
    long firstFixMs = -1, lastFixAt = -1, lastNmeaAt = -1;
    String provider = "-", started = "no";
    Location first;
    String lastLine = "";
    boolean saidEarly;

    static void say(String what) { Log.i("acl", "GPSWALK: " + what); }

    static String ago(long at) {
        return at < 0 ? "never" : ((SystemClock.elapsedRealtime() - at) / 1000) + " s ago";
    }

    void refresh() {
        final long run = (SystemClock.elapsedRealtime() - begin) / 1000;
        final String verdict = fixes > 0 ? "POSITION FOUND"
                : used > 0 || inView > 0 ? "satellites seen, no position yet"
                : nmea > 0 ? "receiver is on, no satellites yet"
                : "nothing from the receiver yet";
        view.setText("GPS walk test\n" + verdict + "\n\n"
                + "running: " + run / 60 + " min " + run % 60 + " s\n"
                + "receiver sentences: " + nmea + " (last " + ago(lastNmeaAt) + ")\n"
                + "satellites in view: " + inView + "\n"
                + "satellites used: " + used + "\n"
                + "strongest signal: " + (bestSignal > 0 ? Math.round(bestSignal) + " dB-Hz" : "-")
                + "\n\n"
                + "first position after: " + (firstFixMs < 0 ? "-" : firstFixMs / 1000 + " s")
                + "\npositions: " + fixes + " (last " + ago(lastFixAt) + ")\n"
                + "source: " + provider + "\n"
                + "accuracy: " + (accuracy < 0 ? "-" : Math.round(accuracy) + " m") + "\n"
                + "speed: " + (fixes == 0 ? "-" : String.format("%.1f km/h", speed * 3.6f)) + "\n"
                + "moved from first position: " + (first == null ? "-" : Math.round(moved) + " m")
                + "\nfarthest: " + (first == null ? "-" : Math.round(farthest) + " m"));
        final String line = "run=" + run + "s nmea=" + nmea + " view=" + inView + " used=" + used
                + " signal=" + Math.round(bestSignal) + " fixes=" + fixes + " ttff="
                + (firstFixMs < 0 ? -1 : firstFixMs / 1000) + "s acc="
                + (accuracy < 0 ? -1 : Math.round(accuracy)) + "m src=" + provider + " moved="
                + Math.round(moved) + "m far=" + Math.round(farthest) + "m";
        // A line every 15 s, and one 5 s after the first position.
        final boolean early = !saidEarly && firstFixMs >= 0
                && SystemClock.elapsedRealtime() - begin - firstFixMs >= 5000;
        if ((run % 15 == 0 || early) && !line.equals(lastLine)) {
            saidEarly |= early;
            lastLine = line;
            say(line);
        }
    }

    void start() {
        try {
            lm.registerGnssStatusCallback(new GnssStatus.Callback() {
                @Override public void onSatelliteStatusChanged(GnssStatus s) {
                    int u = 0;
                    float best = 0;
                    for (int i = 0; i < s.getSatelliteCount(); i++) {
                        if (s.usedInFix(i)) u++;
                        best = Math.max(best, s.getCn0DbHz(i));
                    }
                    inView = s.getSatelliteCount();
                    used = u;
                    bestSignal = best;
                    statusChanges++;
                }
            }, h);
            lm.addNmeaListener((OnNmeaMessageListener) (message, time) -> {
                nmea++;
                lastNmeaAt = SystemClock.elapsedRealtime();
            }, h);
            final LocationListener got = new LocationListener() {
                @Override public void onLocationChanged(Location l) {
                    fixes++;
                    lastFixAt = SystemClock.elapsedRealtime();
                    if (firstFixMs < 0) {
                        firstFixMs = lastFixAt - begin;
                        first = l;
                        say("first position after " + firstFixMs / 1000 + " s, accuracy "
                                + Math.round(l.getAccuracy()) + " m, source " + l.getProvider());
                    }
                    provider = String.valueOf(l.getProvider());
                    accuracy = l.hasAccuracy() ? l.getAccuracy() : -1;
                    speed = l.hasSpeed() ? l.getSpeed() : 0;
                    moved = first.distanceTo(l);
                    farthest = Math.max(farthest, moved);
                }
                @Override public void onProviderEnabled(String p) {}
                @Override public void onProviderDisabled(String p) {}
                @Override public void onStatusChanged(String p, int s, Bundle b) {}
            };
            lm.requestLocationUpdates(LocationManager.GPS_PROVIDER, 1000, 0f, got);
            started = "yes";
            say("asked for precise location; providers " + lm.getProviders(true));
        } catch (SecurityException e) {
            started = "refused";
            say("location was refused");
        }
    }

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        h = new Handler(getMainLooper());
        lm = getSystemService(LocationManager.class);
        view = new TextView(this);
        view.setTextSize(19);
        view.setTextColor(Color.WHITE);
        view.setBackgroundColor(0xFF102840);
        view.setPadding(40, 60, 40, 40);
        setContentView(view);
        final String fine = "android.permission.ACCESS_FINE_LOCATION";
        say("permission at start " + checkSelfPermission(fine));
        if (checkSelfPermission(fine) == 0) start();
        else requestPermissions(new String[] {fine,
                "android.permission.ACCESS_COARSE_LOCATION"}, 1);
        h.post(new Runnable() {
            public void run() { refresh(); h.postDelayed(this, 1000); }
        });
    }

    @Override public void onRequestPermissionsResult(int code, String[] names, int[] results) {
        say("permission answer " + (results.length > 0 && results[0] == 0 ? "precise"
                : results.length > 1 && results[1] == 0 ? "approximate only" : "refused"));
        start();
    }
}
