// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture for tests/integration/run_feature_split_test.py.
// Compiled against AOSP android.jar stubs (Apache-2.0). No GPL-3.0 sources.
//
// The class in the base APK, which the split's classes call. It declares no component.
package com.acl.feature;

import android.util.Log;

public class Main {
    public static void log(String s) {
        Log.i("acl", "FEATURE: " + s);
    }
}
