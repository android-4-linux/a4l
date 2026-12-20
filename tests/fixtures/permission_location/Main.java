// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture. No GPL-3.0 sources.
package com.acl.permissionlocation;

import android.app.Activity;
import android.content.pm.PackageManager;
import android.location.GnssStatus;
import android.location.Location;
import android.location.LocationListener;
import android.location.LocationManager;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;

/**
 * Wants the position, which the test puts at (10.004, 20.004). Asks for the approximate one if
 * its manifest has no more, and for nothing if it has the exact one: a4l then asks by itself.
 */
public class Main extends Activity implements LocationListener {
    private static final String FINE = "android.permission.ACCESS_FINE_LOCATION";
    private static final String COARSE = "android.permission.ACCESS_COARSE_LOCATION";
    private final Handler handler = new Handler(Looper.getMainLooper());
    private LocationManager manager;
    private boolean resumed;
    private boolean allowedInResume;

    private static void log(String s) { System.out.println("PERM: " + s); }

    private void state(String when) {
        String last;
        try {
            manager.getLastKnownLocation(LocationManager.GPS_PROVIDER);
            last = "answered";
        } catch (SecurityException e) {
            last = "refused";
        }
        String gnss;
        try {
            final GnssStatus.Callback cb = new GnssStatus.Callback() { };
            manager.registerGnssStatusCallback(cb, handler);
            manager.unregisterGnssStatusCallback(cb);
            gnss = "answered";
        } catch (SecurityException e) {
            gnss = "refused";
        }
        log(when + " fine " + checkSelfPermission(FINE) + " coarse " + checkSelfPermission(COARSE)
                + " last " + last + " satellites " + gnss);
    }

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        manager = (LocationManager) getSystemService(LOCATION_SERVICE);
        boolean exact = false;
        try {
            for (String p : getPackageManager().getPackageInfo(getPackageName(),
                    PackageManager.GET_PERMISSIONS).requestedPermissions) exact |= FINE.equals(p);
        } catch (PackageManager.NameNotFoundException e) {
            log("FAIL " + e);
        }
        if (exact) {
            await(0);
        } else {
            state("before");
            requestPermissions(new String[] {COARSE}, 1);
        }
    }

    @Override protected void onResume() {
        super.onResume();
        allowedInResume = checkSelfPermission(FINE) == PackageManager.PERMISSION_GRANTED;
        if (!resumed) log("allowed in the first onResume " + allowedInResume);
        resumed = true;
    }

    // Resumed again if the user allowed it after the first time: that is when apps look.
    private void await(final int tries) {
        if (allowedInResume) {
            listen();
        } else if (tries < 100) {
            handler.postDelayed(new Runnable() {
                @Override public void run() { await(tries + 1); }
            }, 100);
        } else {
            log("FAIL not allowed in onResume");
            System.exit(1);
        }
    }

    @Override public void onRequestPermissionsResult(int code, String[] names, int[] grants) {
        log("request " + grants[0]);
        listen();
    }

    private void listen() {
        state("after");
        manager.requestLocationUpdates(LocationManager.GPS_PROVIDER, 0, 0f, this);
    }

    @Override public void onLocationChanged(Location l) {
        final float[] off = new float[1];
        Location.distanceBetween(10.004, 20.004, l.getLatitude(), l.getLongitude(), off);
        log("fix exact " + (off[0] < 1) + " within its accuracy " + (off[0] <= l.getAccuracy())
                + " accuracy " + Math.round(l.getAccuracy()));
        log("PASS");
        System.exit(0);
    }
}
