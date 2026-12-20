// SPDX-License-Identifier: Apache-2.0
// Provenance: a4l host-integration seam; Android runtime permissions (AOSP android.jar stubs,
// Apache-2.0) mapped to the XDG permission store's "devices" table. No GPL-3.0 sources.
package org.acl.internal;

/**
 * Which permissions the app holds. Every permission is granted except the ones that name a
 * device the desktop keeps a decision for, SMS and calls among them
 * ({@code sms-read}, {@code sms-send}, {@code calls-read} and {@code calls-make}, names of
 * a4l's own): those are granted when the desktop's permission
 * store ({@code org.freedesktop.impl.portal.PermissionStore}, table {@code devices}) says
 * {@code yes} for the app's package name, or when {@code ACL_ALLOW_DEVICES} names the device.
 * Anything else is a denial until the app asks ({@link #request}): the user then gets the
 * desktop's own dialog, once, and the answer goes into the store.
 */
public final class HostPermissions {
    private HostPermissions() {}

    // Bound by svc/permission (register_permission_natives).
    static final String FINE = "android.permission.ACCESS_FINE_LOCATION";
    static final String COARSE = "android.permission.ACCESS_COARSE_LOCATION";

    private static native boolean nDeviceAllowed(String device, String app);
    private static native boolean nDeviceRequest(String device, String app, String label);

    /** The store's name for the device a permission guards, or null when it guards none. */
    static String device(String permission) {
        if (permission == null) return null;
        switch (permission) {
            case "android.permission.RECORD_AUDIO":
                return "microphone";
            case "android.permission.CAMERA":
                return "camera";
            // The portal's entry is an accuracy: fine needs EXACT, the other two any.
            case FINE:
                return "location-exact";
            case COARSE:
            case "android.permission.ACCESS_BACKGROUND_LOCATION":
                return "location";
            // The user's messages, sign-in codes among them.
            case "android.permission.READ_SMS":
            case "android.permission.RECEIVE_SMS":
            case "android.permission.RECEIVE_MMS":
            case "android.permission.RECEIVE_WAP_PUSH":
                return "sms-read";
            // Costs money and reaches other people. Reading does not bring it.
            case "android.permission.SEND_SMS":
                return "sms-send";
            // Who calls the user.
            case "android.permission.READ_CALL_LOG":
                return "calls-read";
            // Costs money and reaches other people.
            case "android.permission.CALL_PHONE":
                return "calls-make";
            default:
                return null;
        }
    }

    /** PackageManager.PERMISSION_GRANTED or PERMISSION_DENIED for the app {@code pkg}. */
    public static int check(String permission, String pkg) {
        String device = device(permission);
        if (device == null) return android.content.pm.PackageManager.PERMISSION_GRANTED;
        return allowed(device, pkg) ? android.content.pm.PackageManager.PERMISSION_GRANTED
                                    : android.content.pm.PackageManager.PERMISSION_DENIED;
    }

    /** Whether the store allows the app {@code pkg} the device. */
    static boolean allowed(String device, String pkg) {
        try {
            return pkg != null && nDeviceAllowed(device, pkg);
        } catch (Throwable t) {
            return false;  // native not registered
        }
    }

    /** Whether the user may have to be asked about one of {@code names} (see {@link #request}). */
    static boolean mustAsk(String[] names, String pkg, java.util.Set<String> declared) {
        for (String name : names) {
            if (asks(name, pkg, declared)) return true;
        }
        return false;
    }

    // Android never shows a dialog for a permission the app's manifest does not have.
    private static boolean asks(String name, String pkg, java.util.Set<String> declared) {
        return device(name) != null && pkg != null && declared.contains(name)
                && check(name, pkg) != android.content.pm.PackageManager.PERMISSION_GRANTED;
    }

    /**
     * The result for each of {@code names}, with the user asked where the store has no answer.
     * Waits for the user, so not for the main thread. {@code label} is the app's name.
     */
    static int[] request(String[] names, String pkg, String label,
                         java.util.Set<String> declared) {
        java.util.Set<String> asked = new java.util.HashSet<>();
        for (String name : names) {
            if (!asks(name, pkg, declared)) continue;
            String device = device(name);
            // One question about location, for the most the app can ever ask.
            if (device.startsWith("location"))
                device = declared.contains(FINE) ? "location-exact" : "location";
            if (!asked.add(device)) continue;
            try {
                nDeviceRequest(device, pkg, label);
            } catch (Throwable t) {
                android.util.Log.w("acl", "permission dialog: " + t);  // stays denied
            }
        }
        return results(names, pkg);
    }

    // Granted to every app before a4l asked about them.
    private static final String[] ONCE_GRANTED = {"android.permission.CAMERA", FINE, COARSE};

    // Play services finds the position for the apps that use it, and never asks: on Android it
    // has the permission from the system.
    private static final String PLAY_SERVICES = "com.google.android.gms";

    /**
     * Asks, on a thread of its own, about what the app {@code pkg} had without the user being
     * asked: once where its data is from such a time, and at each start, until there is an
     * answer, for an app that never asks itself, which is one made for Android before 6, and
     * Play services, about the position. The file {@code asked} says that it was done.
     */
    static void askAtStart(android.content.Context app, String pkg, java.io.File asked) {
        final boolean playServices = PLAY_SERVICES.equals(pkg);
        if (!markAsked(asked) && !playServices
                && app.getApplicationInfo().targetSdkVersion >= 23) return;
        final String[] names = playServices ? new String[] {FINE, COARSE} : ONCE_GRANTED;
        final java.util.Set<String> declared = new java.util.HashSet<>(java.util.Arrays.asList(
                HostBootstrap.AppPackageManager.requestedPermissions()));
        Thread asking = new Thread("a4l-permission") {
            @Override public void run() {
                // One of the app's processes at a time: the next one finds the answer.
                try (java.io.RandomAccessFile f = new java.io.RandomAccessFile(asked, "rw");
                     java.nio.channels.FileLock lock = f.getChannel().lock()) {
                    int[] before = results(names, pkg);
                    if (mustAsk(names, pkg, declared)
                            && newlyGranted(before, request(names, pkg, label(app, pkg), declared)))
                        HostBootstrap.permissionsChanged();
                } catch (java.io.IOException e) {
                    android.util.Log.w("acl", "permissions: " + e);
                }
            }
        };
        asking.setDaemon(true);
        asking.start();
    }

    /** True when the file was not there. */
    static boolean markAsked(java.io.File asked) {
        try {
            return asked.createNewFile();
        } catch (java.io.IOException e) {
            android.util.Log.w("acl", "permissions: " + e);
            return false;
        }
    }

    /** The app's name for the dialog. */
    static String label(android.content.Context app, String pkg) {
        try {
            CharSequence title = app.getApplicationInfo().loadLabel(app.getPackageManager());
            if (title != null) return title.toString();
        } catch (Throwable t) {
            // the package name stands in
        }
        return pkg;
    }

    /** Whether {@code after} grants one that {@code before} does not. */
    static boolean newlyGranted(int[] before, int[] after) {
        for (int i = 0; i < after.length; i++) {
            if (after[i] == android.content.pm.PackageManager.PERMISSION_GRANTED
                    && before[i] != after[i]) return true;
        }
        return false;
    }

    /** The result for each of {@code names} as it stands: nobody is asked. */
    static int[] results(String[] names, String pkg) {
        int[] grants = new int[names.length];
        for (int i = 0; i < names.length; i++) grants[i] = check(names[i], pkg);
        return grants;
    }
}
