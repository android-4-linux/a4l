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
 * starts it is also given the messages the modem holds from before, each once.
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
            giveHeld();
        }, "acl-sms");
        t.setDaemon(true);
        t.start();
    }

    // The modem's own memory holds tens of messages; ModemManager's list is not trusted to.
    private static final int MAX_HELD = 500;

    // The default SMS app is given the messages that came while it did not run: the modem
    // holds them, and on Android the app would have been started for each. Oldest first, and
    // each once (SmsStore keeps which). Another app is told only of what comes while it runs.
    private static void giveHeld() {
        if (!HostPermissions.roleHeld(HostPermissions.ROLE_SMS) || !allowed()) return;
        final String[][] held = ModemBridge.storedSms(MAX_HELD);
        java.util.Arrays.sort(held, (a, b) ->
                Long.compare(SmsPdu.millis(a[2]), SmsPdu.millis(b[2])));
        int given = 0;
        for (String[] m : held) {
            if (SmsStore.give(m[0], m[1], m[2]) != SmsStore.GIVEN_NOW) continue;
            deliver(m[0], m[1], m[2], true);
            given++;
        }
        if (held.length > 0) {
            android.util.Log.i("acl.telephony", given + " of the " + held.length
                    + " SMS the modem holds given to the default SMS app");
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
        if (role && SmsStore.give(number, text, time) == SmsStore.GIVEN_BEFORE) return;
        deliver(number, text, time, role);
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
