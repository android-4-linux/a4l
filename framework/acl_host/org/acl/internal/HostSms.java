// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l; android.provider.Telephony.Sms.Intents.SMS_RECEIVED_ACTION as the
// Android SDK documents it. No GPL-3.0 sources.
package org.acl.internal;

import android.content.Intent;
import android.telephony.SubscriptionManager;

/**
 * SMS from the host's modem, given to the app as SMS_RECEIVED while the user lets it read SMS
 * ({@code sms-read}, HostPermissions). The app is told of messages that come while it runs and
 * has a receiver for them; a4l does not start an app for one. Where the app's processes run
 * apart, each that has a receiver hears of the message by itself.
 *
 * <p>An app that has the SMS role (HostPermissions) is given SMS_DELIVER first, as Android's
 * default SMS app is. It is the one to write the message to the SMS store (SmsStore). When it
 * starts it is also given the messages that came while it did not run, each once: those the
 * broker kept for it and those the modem holds.
 *
 * <p>What a message says and who sent it are never logged.
 */
final class HostSms {
    private HostSms() {}

    static final String RECEIVED = android.provider.Telephony.Sms.Intents.SMS_RECEIVED_ACTION;

    private static boolean sListening;

    /** The app has a receiver for SMS. Returns at once; ModemManager is asked on a thread. */
    static synchronized void listen() {
        if (sListening) return;
        sListening = true;
        final Thread t = new Thread(() -> {
            ModemBridge.listenSms();
            giveMissed();
        }, "acl-sms");
        t.setDaemon(true);
        t.start();
    }

    // The modem's own memory holds tens of messages; ModemManager's list is not trusted to.
    private static final int MAX_HELD = 500;

    // What the broker keeps in a file: the number, the time and the text, a line feed
    // between them (src/broker/sms_keeper.h). Far past any text in parts.
    private static final int MAX_KEPT_BYTES = 70 * 1024;
    private static final String KEPT_SUFFIX = ".sms";

    // The messages the broker kept, by name, which is by when they came. A file that is not
    // one of its own is left where it is and not read.
    private static java.io.File[] kept() {
        final java.io.File dir = SmsStore.keptDir();
        final java.io.File[] files = dir == null ? null
                : dir.listFiles((d, name) -> name.endsWith(KEPT_SUFFIX));
        if (files == null) return new java.io.File[0];
        java.util.Arrays.sort(files);
        return files;
    }

    // Number, text and time, or null for a file that is not a kept message.
    private static String[] readKept(java.io.File f) {
        try {
            if (java.nio.file.Files.isSymbolicLink(f.toPath()) || !f.isFile()
                    || f.length() > MAX_KEPT_BYTES) {
                return null;
            }
            final String s = new String(java.nio.file.Files.readAllBytes(f.toPath()),
                    java.nio.charset.StandardCharsets.UTF_8);
            final int a = s.indexOf('\n');
            final int b = a < 0 ? -1 : s.indexOf('\n', a + 1);
            if (b < 0 || b + 1 >= s.length()) return null;
            return new String[] {s.substring(0, a), s.substring(b + 1), s.substring(a + 1, b)};
        } catch (java.io.IOException | RuntimeException e) {
            return null;
        }
    }

    // The default SMS app is given the messages that came while it did not run, as on
    // Android it would have been started for each: those the broker kept, and those the
    // modem still holds. Oldest first, and each once (SmsStore keeps which). Another app is
    // told only of what comes while it runs.
    private static void giveMissed() {
        if (!HostPermissions.roleHeld(HostPermissions.ROLE_SMS) || !allowed()) return;
        final java.util.ArrayList<String[]> all = new java.util.ArrayList<>();
        final java.util.ArrayList<java.io.File> read = new java.util.ArrayList<>();
        for (java.io.File f : kept()) {
            final String[] m = readKept(f);
            if (m == null) continue;
            all.add(m);
            read.add(f);
        }
        final int fromBroker = all.size();
        final String[][] held = ModemBridge.storedSms(MAX_HELD);
        all.addAll(java.util.Arrays.asList(held));
        if (all.isEmpty()) return;
        // A stable sort: two of one time stay as they came.
        all.sort((a, b) -> Long.compare(SmsPdu.millis(a[2]), SmsPdu.millis(b[2])));
        int given = 0;
        for (String[] m : all) {
            final int g = SmsStore.give(m[0], m[1], m[2]);
            if (g == SmsStore.NO_STORE) return;  // the kept ones stay for the next start
            if (g != SmsStore.GIVEN_NOW) continue;
            deliver(m[0], m[1], m[2], true);
            given++;
        }
        // Each was given, now or before: the store has which, the file is not needed.
        for (java.io.File f : read) f.delete();
        android.util.Log.i("acl.telephony", given + " SMS given to the default SMS app, of "
                + fromBroker + " the broker kept and " + held.length + " the modem holds");
    }

    // A message the app was told of as it came is one the broker kept too. Its file goes;
    // one the app was not told of is given.
    private static void takeKept() {
        for (java.io.File f : kept()) {
            final String[] m = readKept(f);
            if (m == null) continue;
            final int g = SmsStore.give(m[0], m[1], m[2]);
            if (g == SmsStore.NO_STORE) return;
            if (g == SmsStore.GIVEN_NOW) deliver(m[0], m[1], m[2], true);
            f.delete();
        }
    }

    /** The application was made: listen if its manifest has a receiver for SMS here. */
    static void applicationCreated() {
        final android.content.Context c = HostBootstrap.sAppContext;
        if (c != null && (!ManifestReceivers.receiversFor(
                new Intent(RECEIVED).setPackage(c.getPackageName())).isEmpty()
                || !ManifestReceivers.receiversFor(new Intent(HostPermissions.SMS_DELIVER)
                        .setPackage(c.getPackageName())).isEmpty())) {
            listen();
        }
    }

    static boolean allowed() {
        final android.content.Context c = HostBootstrap.sAppContext;
        return c != null && HostPermissions.check(android.Manifest.permission.RECEIVE_SMS,
                c.getPackageName()) == android.content.pm.PackageManager.PERMISSION_GRANTED;
    }

    static void received(String number, String text, String time) {
        final boolean role = HostPermissions.roleHeld(HostPermissions.ROLE_SMS);
        // One that was given already, when the app started, is not given again.
        if (role && SmsStore.give(number, text, time) == SmsStore.GIVEN_BEFORE) {
            takeKept();
            return;
        }
        deliver(number, text, time, role);
        if (role) takeKept();
    }

    private static void deliver(String number, String text, String time, boolean role) {
        final android.content.Context c = HostBootstrap.sAppContext;
        if (c == null) return;
        final Object[] pdus;
        try {
            pdus = SmsPdu.deliver(number, text, time);
        } catch (com.android.internal.telephony.EncodeException | RuntimeException e) {
            // The class alone: the message of one can quote the text.
            android.util.Log.w("acl.telephony", "an SMS could not be passed on: "
                    + e.getClass().getName());
            return;
        }
        if (role) {
            final Intent d = new Intent(HostPermissions.SMS_DELIVER).setPackage(c.getPackageName());
            d.putExtra("pdus", pdus);
            d.putExtra("format", android.telephony.SmsMessage.FORMAT_3GPP);
            SubscriptionManager.putSubscriptionIdExtra(d, HostTelephony.SUB_ID);
            d.putExtra("phone", 0);
            ManifestReceivers.deliver(d);
        }
        // Named as the app's own, as SMS_RECEIVED reaches manifest receivers on Android.
        final Intent i = new Intent(RECEIVED).setPackage(c.getPackageName());
        i.putExtra("pdus", pdus);
        i.putExtra("format", android.telephony.SmsMessage.FORMAT_3GPP);
        SubscriptionManager.putSubscriptionIdExtra(i, HostTelephony.SUB_ID);
        i.putExtra("phone", 0);
        HostBootstrap.deliverBroadcast(i);
        ManifestReceivers.deliver(i);
    }
}
