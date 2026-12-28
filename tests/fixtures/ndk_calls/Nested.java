// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture. No GPL-3.0 sources.
//
// Made by ndkcalls.c's JNI_OnLoad: it loads that library again, from inside its own load.
package com.acl.ndkcalls;

class Nested {
    static final int seen;

    static {
        System.loadLibrary("ndkcalls");
        int n = -1;
        try {
            n = loads();
        } catch (UnsatisfiedLinkError e) {
            android.util.Log.i("acl", "NC: nested load: " + e);
        }
        seen = n;
    }

    static native int loads();
}
