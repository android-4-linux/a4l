// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture. No GPL-3.0 sources.
//
// The Activity App.java adds. It is in the APK's assets/late.dex, not in classes.dex.
package com.acl.late;

import android.app.Activity;
import android.os.Bundle;
import android.util.Log;

public class Main extends Activity {
    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        Log.i("acl", "LATE: created in " + getApplication().getClass().getSimpleName());
    }

    @Override protected void onResume() {
        super.onResume();
        Log.i("acl", "LATE: resumed");
        System.exit(0);
    }
}
