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
 * a4l has no dialog to ask the user with, so anything else is a denial.
 */
public final class HostPermissions {
    private HostPermissions() {}

    // Bound by svc/permission (register_permission_natives).
    private static native boolean nDeviceAllowed(String device, String app);

    /** The store's name for the device a permission guards, or null when it guards none. */
    static String device(String permission) {
        if (permission == null) return null;
        switch (permission) {
            case "android.permission.RECORD_AUDIO":
                return "microphone";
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
        boolean allowed;
        try {
            allowed = pkg != null && nDeviceAllowed(device, pkg);
        } catch (Throwable t) {
            allowed = false;  // native not registered
        }
        return allowed ? android.content.pm.PackageManager.PERMISSION_GRANTED
                       : android.content.pm.PackageManager.PERMISSION_DENIED;
    }
}
