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
    private static native boolean nDeviceRequest(String device, String app, String label,
            boolean refusedOnly);
    private static native boolean nDeviceRefusedOnce(String device, String app);
    private static native boolean nWatchStore();
    private static native boolean nAskOnce(String question, String app, String label);

    // PackageManager.addOnPermissionsChangeListener: Play services registers one, and
    // looks again at what an app may do when told that its permissions changed. Without
    // the call it kept Maps' position refused after the user had allowed it on the
    // settings page, and Maps kept its location button crossed out.
    private static final java.util.concurrent.CopyOnWriteArrayList<
            android.content.pm.PackageManager.OnPermissionsChangedListener> sChangeListeners =
            new java.util.concurrent.CopyOnWriteArrayList<>();
    private static final java.util.concurrent.atomic.AtomicBoolean sWatching =
            new java.util.concurrent.atomic.AtomicBoolean();

    /** Told of each app whose answer in the permission store changes, on the main thread. */
    static void addChangeListener(
            android.content.pm.PackageManager.OnPermissionsChangedListener l) {
        if (l == null) return;
        sChangeListeners.addIfAbsent(l);
        watchStore();
    }

    /** From the first who wants to know on: most apps have none. */
    static void watchStore() {
        if (sWatching.compareAndSet(false, true)) {
            try {
                nWatchStore();
            } catch (Throwable t) {
                // native not registered: no store to watch
            }
        }
    }

    static void removeChangeListener(
            android.content.pm.PackageManager.OnPermissionsChangedListener l) {
        if (l != null) sChangeListeners.remove(l);
    }

    // Called by svc/permission on its watcher thread.
    private static void storeChanged(String app) {
        if (app == null) return;
        AppAccounts.storeChanged(app);
        if (sChangeListeners.isEmpty()) return;
        new android.os.Handler(android.os.Looper.getMainLooper()).post(() -> {
            final int uid = HostBootstrap.uidOfPackage(app);
            if (uid < 0) return;  // not an app a4l knows
            for (android.content.pm.PackageManager.OnPermissionsChangedListener l
                    : sChangeListeners) {
                try {
                    l.onPermissionsChanged(uid);
                } catch (Throwable t) {
                    System.err.println("acl permissions: a change listener failed: " + t);
                }
            }
        });
    }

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
            // Android's "Nearby devices": what is near and what is paired. a4l has no
            // Wi-Fi Direct and no UWB; their permissions are named here all the same.
            case "android.permission.BLUETOOTH_SCAN":
            case "android.permission.BLUETOOTH_CONNECT":
            case "android.permission.BLUETOOTH_ADVERTISE":
            case "android.permission.NEARBY_WIFI_DEVICES":
            case "android.permission.UWB_RANGING":
                return "nearby";
            // The modem's and the calls' state, and the phone's own number.
            case "android.permission.READ_PHONE_STATE":
            case "android.permission.READ_PHONE_NUMBERS":
                return "phone-state";
            // Taking part in calls, as making them does.
            case "android.permission.ANSWER_PHONE_CALLS":
            case "android.permission.ACCEPT_HANDOVER":
            case "android.permission.USE_SIP":
            case "android.permission.PROCESS_OUTGOING_CALLS":
                return "calls-make";
            case "android.permission.WRITE_CALL_LOG":
            case "android.permission.ADD_VOICEMAIL":
                return "calls-read";
            case "android.permission.READ_CELL_BROADCASTS":
                return "sms-read";
            // Allowed unless the user has turned them off: the desktop asks
            // nobody about notifications.
            case "android.permission.POST_NOTIFICATIONS":
                return "notification";
            default:
                return null;
        }
    }

    /** PackageManager.PERMISSION_GRANTED or PERMISSION_DENIED for the app {@code pkg}. */
    public static int check(String permission, String pkg) {
        String device = device(permission);
        if (device == null) return android.content.pm.PackageManager.PERMISSION_GRANTED;
        if (allowed(device, pkg)) return android.content.pm.PackageManager.PERMISSION_GRANTED;
        // Through the SMS role, for an app that could have it. Asked last and of such an
        // app only: an answer is kept for a second, and every other app's check would
        // cost a second call to the store each time it ran out.
        return inSmsRole(device) && canBeSmsApp(pkg) && allowed(SMS_APP, pkg)
                ? android.content.pm.PackageManager.PERMISSION_GRANTED
                : android.content.pm.PackageManager.PERMISSION_DENIED;
    }

    // The app's package and the Android it was made for; null and 0 where there is no app.
    private static String appPackage() {
        final android.content.Context c = HostBootstrap.sAppContext;
        return c != null ? c.getPackageName() : null;
    }
    static int appTarget() {
        final android.content.Context c = HostBootstrap.sAppContext;
        return c != null ? c.getApplicationInfo().targetSdkVersion : 0;
    }
    /** Whether the app has the permission; true where there is no app, as for a4l's own code. */
    static boolean appHas(String permission) {
        final String pkg = appPackage();
        return pkg == null
                || check(permission, pkg) == android.content.pm.PackageManager.PERMISSION_GRANTED;
    }

    /**
     * Android 12's rule for Bluetooth. An app made for it needs BLUETOOTH_SCAN to look for
     * devices, BLUETOOTH_CONNECT for the adapter and the devices it knows, BLUETOOTH_ADVERTISE
     * to be seen. One made for an earlier Android needs the position to look, and nothing else.
     */
    public static boolean mayBluetooth(String permission) {
        if (appPackage() == null) return true;
        final int target = appTarget();
        if (target >= 31) return appHas(permission);
        if (!"android.permission.BLUETOOTH_SCAN".equals(permission)) return true;
        return appHas(FINE) || (target < 29 && appHas(COARSE));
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
        return request(names, pkg, label, declared, false);
    }

    private static int[] request(String[] names, String pkg, String label,
                                 java.util.Set<String> declared, boolean refusedOnly) {
        java.util.Set<String> asked = new java.util.HashSet<>();
        for (String name : names) {
            if (!asks(name, pkg, declared)) continue;
            String device = device(name);
            // One question about location, for the most the app can ever ask.
            if (device.startsWith("location"))
                device = declared.contains(FINE) ? "location-exact" : "location";
            if (!asked.add(device)) continue;
            try {
                nDeviceRequest(device, pkg, label, refusedOnly);
            } catch (Throwable t) {
                android.util.Log.w("acl", "permission dialog: " + t);  // stays denied
            }
        }
        return results(names, pkg);
    }

    /** PackageManager.shouldShowRequestPermissionRationale: refused once, and not for good. */
    static boolean refusedOnce(String name, String pkg) {
        String[] declared = HostBootstrap.AppPackageManager.requestedPermissions();
        if (declared == null || !java.util.Arrays.asList(declared).contains(name)) return false;
        String device = device(name);
        try {
            return device != null && pkg != null && nDeviceRefusedOnce(device, pkg);
        } catch (Throwable t) {
            return false;  // native not registered
        }
    }

    /** Whether {@code intent} opens the settings page of the app {@code pkg}. */
    static boolean isSettingsPage(android.content.Intent intent, String pkg) {
        if (intent == null || pkg == null || intent.getComponent() != null
                || !android.provider.Settings.ACTION_APPLICATION_DETAILS_SETTINGS.equals(
                        intent.getAction())) return false;
        android.net.Uri of = intent.getData();
        return of != null && "package".equals(of.getScheme())
                && pkg.equals(of.getSchemeSpecificPart());
    }

    private static final java.util.concurrent.atomic.AtomicBoolean sPageOpen =
            new java.util.concurrent.atomic.AtomicBoolean();

    /**
     * The app's settings page, where an app sends the user after a final no: here the questions
     * the user has said no to, again, one after another. {@code done} runs when the user is back,
     * on the main thread before onResume. False when the page is open.
     */
    static boolean openSettingsPage(android.content.Context app, String pkg, Runnable done) {
        if (!sPageOpen.compareAndSet(false, true)) return false;
        final String[] names = HostBootstrap.AppPackageManager.requestedPermissions();
        Thread asking = new Thread("a4l-permission") {
            @Override public void run() {
                try {
                    if (names != null) {
                        HostBootstrap.settingsPageOpened();
                        request(names, pkg, label(app, pkg),
                                new java.util.HashSet<>(java.util.Arrays.asList(names)), true);
                        nDeviceRequest(ACCOUNTS, pkg, label(app, pkg), true);
                    }
                } catch (UnsatisfiedLinkError e) {
                    // native not registered: nothing to ask with
                } finally {
                    sPageOpen.set(false);
                    HostBootstrap.settingsPageClosed(done);
                }
            }
        };
        asking.setDaemon(true);
        asking.start();
        return true;
    }

    // Android gives these to an app made for a version before 6 when it is installed.
    private static final String[] AT_INSTALL = {"android.permission.CAMERA", FINE, COARSE};

    /**
     * Any other app is asked about when it asks itself, and at no other time. One made for
     * Android before 6 never does: the user is asked at its start, until there is an answer,
     * on a thread of its own.
     */
    static void askAtStart(android.content.Context app, String pkg) {
        if (app.getApplicationInfo().targetSdkVersion >= 23) return;
        final java.util.Set<String> declared = new java.util.HashSet<>(java.util.Arrays.asList(
                HostBootstrap.AppPackageManager.requestedPermissions()));
        Thread asking = new Thread("a4l-permission") {
            @Override public void run() {
                int[] before = results(AT_INSTALL, pkg);
                if (mustAsk(AT_INSTALL, pkg, declared) && newlyGranted(before,
                        request(AT_INSTALL, pkg, label(app, pkg), declared)))
                    HostBootstrap.permissionsChanged();
            }
        };
        asking.setDaemon(true);
        asking.start();
    }

    // Android's SMS role (RoleManager.ROLE_SMS): the user's text message app. An app gets it
    // by asking for the role, not for permissions, and the role brings the permissions: a
    // messaging app never requests READ_SMS. One answer in the store, for one question.
    static final String SMS_APP = "sms-app";
    static final String ROLE_SMS = "android.app.role.SMS";
    static final String REQUEST_ROLE = "android.app.role.action.REQUEST_ROLE";
    static final String SMS_DELIVER = "android.provider.Telephony.SMS_DELIVER";

    // What the role brings. Android's brings contacts, storage, the camera and the
    // microphone as well; those are asked for here when the app asks.
    private static boolean inSmsRole(String device) {
        return "sms-read".equals(device) || "sms-send".equals(device)
                || "phone-state".equals(device);
    }

    // Whether the app this process runs has a receiver for SMS_DELIVER, read from its
    // manifest once: 0 unknown, 1 yes, 2 no.
    private static volatile int sCanBeSmsApp;

    private static boolean canBeSmsApp(String pkg) {
        if (pkg == null || !pkg.equals(appPackage())) return false;
        int can = sCanBeSmsApp;
        if (can == 0) {
            can = ManifestReceivers.receiversFor(
                    new android.content.Intent(SMS_DELIVER).setPackage(pkg)).isEmpty() ? 2 : 1;
            sCanBeSmsApp = can;
        }
        return can == 1;
    }

    /** RoleManager.isRoleAvailable: a4l has the role where it has text messages. */
    static boolean roleAvailable(String role) {
        final android.content.Context c = HostBootstrap.sAppContext;
        return ROLE_SMS.equals(role) && c != null && c.getPackageManager().hasSystemFeature(
                android.content.pm.PackageManager.FEATURE_TELEPHONY_MESSAGING);
    }

    /** RoleManager.isRoleHeld, for the app this process runs. */
    static boolean roleHeld(String role) {
        final String pkg = appPackage();
        return roleAvailable(role) && canBeSmsApp(pkg) && allowed(SMS_APP, pkg);
    }

    /** The app that has the role, as far as this process knows: itself or nobody. */
    static String roleHolder(String role) {
        return roleHeld(role) ? appPackage() : null;
    }

    /** Whether {@code intent} is RoleManager.createRequestRoleIntent's. */
    static boolean isRoleRequest(android.content.Intent intent) {
        return intent != null && REQUEST_ROLE.equals(intent.getAction());
    }

    /**
     * Whether the app {@code pkg} has the role {@code intent} asks for, the user asked where
     * the store has no answer. Android offers the SMS role only to an app that can take a
     * message: one with a receiver for SMS_DELIVER. No other role can be had. Waits for the
     * user, so not for the main thread.
     */
    static boolean requestRole(android.content.Context app, String pkg,
                               android.content.Intent intent) {
        final String role = intent.getStringExtra("android.intent.extra.ROLE_NAME");
        if (!roleAvailable(role) || pkg == null) return false;
        if (!canBeSmsApp(pkg)) {
            android.util.Log.w("acl", "the SMS role was asked for by an app with no receiver"
                    + " for SMS_DELIVER");
            return false;
        }
        if (allowed(SMS_APP, pkg)) return true;
        try {
            nDeviceRequest(SMS_APP, pkg, label(app, pkg), false);
        } catch (Throwable t) {
            android.util.Log.w("acl", "permission dialog: " + t);  // stays denied
        }
        return allowed(SMS_APP, pkg);
    }

    /**
     * The user's answer to a question that is asked each time, kept nowhere. False too where
     * there is no dialog to ask with. Waits for the user, so not for the main thread.
     */
    static boolean askOnce(String question, android.content.Context app, String pkg) {
        try {
            return nAskOnce(question, pkg, label(app, pkg));
        } catch (Throwable t) {
            android.util.Log.w("acl", "permission dialog: " + t);
            return false;
        }
    }

    /**
     * Whether the app {@code pkg} may install and remove apps: the store's answer, with
     * the user asked where it has none. Android asks before an app that does not hold
     * the install permission installs; the Play Store and Play services hold it, and the
     * store answers yes for them. Waits for the user, so not for the main thread.
     */
    static boolean mayInstall(android.content.Context app, String pkg) {
        final String device = "install-apps";
        if (allowed(device, pkg)) return true;
        try {
            nDeviceRequest(device, pkg, label(app, pkg), false);
        } catch (Throwable t) {
            android.util.Log.w("acl", "permission dialog: " + t);  // stays denied
        }
        return allowed(device, pkg);
    }

    // Whether an app sees the accounts another app keeps, as Play services does the user's Google
    // accounts. No permission of Android's says so: there an app is shown an account the user
    // picked for it, or all of them with the contacts.
    static final String ACCOUNTS = "accounts";

    /**
     * Asks the user whether the app {@code pkg} may see their accounts, where the store has no
     * answer. The first no is kept: the app never asks for this itself, so it would be asked
     * again each time it looks. Waits for the user, so not for the main thread.
     */
    static void askAccounts(android.content.Context app, String pkg) {
        try {
            nDeviceRequest(ACCOUNTS, pkg, label(app, pkg), false);
        } catch (Throwable t) {
            android.util.Log.w("acl", "permission dialog: " + t);  // stays denied
        }
    }

    private static native void nForgetAnswers(String app);

    /**
     * The package has been uninstalled: what the user said about it goes with it, as on Android,
     * and it is asked about again should it return. Waits for the store.
     */
    static void uninstalled(String pkg) {
        try {
            nForgetAnswers(pkg);
        } catch (Throwable t) {
            android.util.Log.w("acl", "permissions of " + pkg + " not cleared: " + t);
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
