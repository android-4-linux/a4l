// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l; Android SDK docs (WindowManager.LayoutParams.screenBrightness). No
// GPL-3.0 sources.
package org.acl.internal;

/**
 * The screen's brightness while the app is on it: what its window asks for
 * (WindowManager.LayoutParams.screenBrightness), and a level a camera's picture can be judged by
 * while a preview runs. The level from before is put back when neither holds, when the app leaves
 * the screen and when it exits, unless someone else has set another since. A process that is
 * killed does not put it back.
 */
final class ScreenBrightness {
    private ScreenBrightness() {}

    /** The least while a camera's preview runs, of 255. A brighter screen is left as it is. */
    static final int PREVIEW = 153;

    private static volatile boolean sPreviewing;
    private static boolean sHooked;
    private static int sWanted = -1;  // the level last asked for, or -1. Guarded by the class
    private static int sBefore = -1;  // the level before a4l set one, or -1. Guarded by the class
    private static int sSet = -1;     // the level a4l set, as read back. Guarded by the class

    /** From svc/camera, on the app's thread: a preview started, or the last one stopped. */
    static void previewing(boolean on) {
        sPreviewing = on;
        // follow() looks when the main thread is idle; it may have nothing else to do.
        new android.os.Handler(android.os.Looper.getMainLooper()).post(() -> {});
    }

    /**
     * What the app wants now: {@code window} is the shown window's screenBrightness, below 0 for
     * no wish; {@code shown} whether the app is on the screen. Main thread, when it is idle.
     */
    static void follow(float window, boolean shown) {
        // 0 is the dimmest on Android, not off.
        final int wanted = !shown ? -1
                : window >= 0 ? Math.max(1, Math.round(Math.min(window, 1f) * 255))
                : sPreviewing ? PREVIEW : -1;
        final boolean floor = window < 0;
        synchronized (ScreenBrightness.class) {
            if (wanted == sWanted) return;
            sWanted = wanted;
            if (wanted < 0) {
                restore();
                return;
            }
            final int now = PowerBridge.screenBrightness();
            if (now < 0) return;  // no backlight
            // Set by someone else since: that is the level to go back to.
            if (sBefore < 0 || now != sSet) sBefore = now;
            final int level = floor ? Math.max(wanted, sBefore) : wanted;
            if (level == now) {
                sSet = now;
                return;
            }
            if (!PowerBridge.setScreenBrightness(level)) {
                sBefore = -1;
                return;
            }
            sSet = PowerBridge.screenBrightness();
            hook();
        }
    }

    // Under the class's lock.
    private static void restore() {
        if (sBefore >= 0 && sBefore != sSet && PowerBridge.screenBrightness() == sSet) {
            PowerBridge.setScreenBrightness(sBefore);
        }
        sBefore = sSet = -1;
    }

    private static void hook() {
        if (sHooked) return;
        sHooked = true;
        Runtime.getRuntime().addShutdownHook(new Thread(() -> {
            synchronized (ScreenBrightness.class) {
                restore();
            }
        }, "acl-brightness"));
    }
}
