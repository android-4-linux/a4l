// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture. No GPL-3.0 sources.
package com.acl.ndkcalls;

/** A class the app and a second package have, each its own: see Main.ownClasses. */
public class Twin {
    /** The class of this name that the library found as it was loaded. */
    public static native Class<?> found();

    public static void load() {
        System.loadLibrary("twin");
    }
}
