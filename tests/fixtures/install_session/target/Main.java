// SPDX-License-Identifier: Apache-2.0
// Provenance: original test fixture; Android SDK public API (android.app.Activity). No GPL-3.0
// sources.
//
// The app the installer fixture installs: its launcher Activity logs that it was started,
// with its version, so the test sees a run from the package directory. It also logs the
// package broadcasts it gets, which for a package another app installs come from the broker.
// A second Activity takes the app's links and logs the one it was started with.
package com.acl.target;

import android.app.Activity;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.os.Bundle;
import android.util.Log;

public class Main extends Activity {
    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        long version = -1;
        try {
            version = getPackageManager().getPackageInfo(getPackageName(), 0).versionCode;
        } catch (Exception e) {
            Log.w("acl", "INSTALL: target version: " + e);
        }
        Log.i("acl", "INSTALL: target created version=" + version + " from "
                + getApplicationInfo().sourceDir);
        // Whether ART took this app's compiled code: its odex file is then mapped.
        boolean compiled = false;
        try (java.io.BufferedReader r = new java.io.BufferedReader(
                new java.io.FileReader("/proc/self/maps"))) {
            for (String line; (line = r.readLine()) != null; ) {
                if (line.endsWith("/base.odex")) compiled = true;
            }
        } catch (Exception e) {
            Log.w("acl", "INSTALL: target maps: " + e);
        }
        Log.i("acl", "INSTALL: target compiled=" + compiled);
        final IntentFilter f = new IntentFilter();
        f.addAction(Intent.ACTION_PACKAGE_ADDED);
        f.addAction(Intent.ACTION_PACKAGE_REPLACED);
        f.addAction(Intent.ACTION_PACKAGE_REMOVED);
        f.addAction(Intent.ACTION_PACKAGE_FULLY_REMOVED);
        f.addDataScheme("package");
        registerReceiver(new BroadcastReceiver() {
            @Override public void onReceive(Context c, Intent i) {
                final String name = i.getData().getSchemeSpecificPart();
                // As Play services' own receiver of these does: it goes on with goAsync
                // and finishes on another thread, which needs a PendingResult.
                final PendingResult later = goAsync();
                new Thread(() -> later.finish()).start();
                Log.i("acl", "INSTALL: target heard "
                        + i.getAction().substring(i.getAction().lastIndexOf('.') + 1) + " "
                        + name + " replacing=" + i.getBooleanExtra(Intent.EXTRA_REPLACING, false)
                        + " data_removed=" + i.getBooleanExtra(Intent.EXTRA_DATA_REMOVED, false)
                        + " uid=" + (i.getIntExtra(Intent.EXTRA_UID, -1) > 0)
                        + " async=" + (later != null));
            }
        }, f, 2 /* Context.RECEIVER_EXPORTED */);
    }

    /** The Activity that takes this app's links (a4ltarget:), started by `a4l open --view=`. */
    public static class Link extends Activity {
        @Override protected void onCreate(Bundle b) {
            super.onCreate(b);
            said(this, getIntent());
        }

        @Override protected void onNewIntent(Intent i) {
            super.onNewIntent(i);
            said(this, i);
        }

        // For a web link also who takes it where this app is named, and where none is.
        private static void said(Activity a, Intent i) {
            String web = "";
            if ("https".equals(i.getScheme())) {
                final Intent v = new Intent(Intent.ACTION_VIEW, i.getData());
                web = " own=" + a.getPackageName().equals(taker(a,
                                new Intent(v).setPackage(a.getPackageName())))
                        + " unnamed=" + taker(a, v);
            }
            Log.i("acl", "INSTALL: target link " + i.getAction() + " " + i.getData()
                    + " browsable=" + i.hasCategory(Intent.CATEGORY_BROWSABLE) + web);
        }

        private static String taker(Activity a, Intent i) {
            final android.content.pm.ResolveInfo r = a.getPackageManager().resolveActivity(i, 0);
            return r == null ? "none" : r.activityInfo.packageName;
        }
    }
}
