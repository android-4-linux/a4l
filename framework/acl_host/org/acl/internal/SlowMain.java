// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code; android.os.Looper.setMessageLogging and android.util.Printer
// as the Android SDK documents them. No GPL-3.0 sources.
package org.acl.internal;

/**
 * ACL_SLOW_MAIN=&lt;ms&gt;: each message on the main thread that runs that long or longer is
 * logged with what Looper says it is (its Handler, callback and what). The present loop draws
 * only between messages, so these are what hold frames up. Looper describes every message
 * while a printer is set, a string each, so it is for diagnosis only.
 */
final class SlowMain {
    private static final String DISPATCH = ">>>>> Dispatching to ";
    private static final String FINISHED = "<<<<< Finished to ";

    private SlowMain() {}

    static void install() {
        final String value = System.getenv("ACL_SLOW_MAIN");
        if (value == null) return;
        long ms;
        try {
            ms = Long.parseLong(value.trim());
        } catch (NumberFormatException e) {
            ms = 100;
        }
        final long limit = Math.max(1, ms);
        android.os.Looper.getMainLooper().setMessageLogging(new android.util.Printer() {
            private long start;
            private String what;

            @Override public void println(String x) {
                if (x.startsWith(DISPATCH)) {
                    start = android.os.SystemClock.uptimeMillis();
                    what = x.substring(DISPATCH.length());
                } else if (x.startsWith(FINISHED) && what != null) {
                    final long took = android.os.SystemClock.uptimeMillis() - start;
                    if (took >= limit) {
                        android.util.Log.i("acl", "slow main: " + took + " ms in " + what);
                    }
                    what = null;
                }
            }
        });
        android.util.Log.i("acl", "slow main: logging main-thread messages of " + limit
                + " ms or more");
    }
}
