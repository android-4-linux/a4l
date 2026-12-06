// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; android.os.StatFs as the Android SDK documents it.
// No GPL-3.0 sources.
//
// For the statfs-data test. Asks StatFs about "/data" by name, as SQLiteGlobal does for its
// page size, and about a path that does not exist, which must still be refused. Logs
// "STATFS: <name> ok" or "STATFS: <name> FAIL <what>", then "STATFS: done".
package com.acl.statfs;

import android.app.Activity;
import android.os.Bundle;
import android.os.StatFs;
import android.util.Log;

public class Main extends Activity {
    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        try {
            StatFs s = new StatFs("/data");
            long bs = s.getBlockSizeLong();
            Log.i("acl", bs > 0 && s.getBlockCountLong() > 0
                    ? "STATFS: data ok" : "STATFS: data FAIL block size " + bs);
        } catch (Throwable t) {
            Log.i("acl", "STATFS: data FAIL " + t);
        }
        try {
            new StatFs("/no-such-directory-a4l");
            Log.i("acl", "STATFS: missing FAIL no exception");
        } catch (IllegalArgumentException e) {
            Log.i("acl", "STATFS: missing ok");
        }
        Log.i("acl", "STATFS: done");
    }
}
