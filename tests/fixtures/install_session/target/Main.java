// SPDX-License-Identifier: Apache-2.0
// Provenance: original test fixture; Android SDK public API (android.app.Activity). No GPL-3.0
// sources.
//
// The app the installer fixture installs: its launcher Activity logs that it was started,
// with its version, so the test sees a run from the package directory.
package com.acl.target;

import android.app.Activity;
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
    }
}
