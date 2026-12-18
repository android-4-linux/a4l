// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l; android.telecom.TelecomManager.placeCall and Intent.ACTION_CALL as
// the Android SDK documents them. No GPL-3.0 sources.
package org.acl.internal;

import android.content.Context;
import android.content.Intent;
import android.net.Uri;
import android.telephony.ServiceState;
import android.telephony.TelephonyManager;
import java.util.regex.Pattern;

/**
 * Calls an app makes, with TelecomManager.placeCall or ACTION_CALL, by the host's modem. A call
 * costs money and reaches other people, so the user has to let the app make them ({@code
 * calls-make}, HostPermissions); without it the app gets a SecurityException, as on Android.
 *
 * <p>Not called are short numbers, which can be a paid service (SmsSender.isShort), and codes
 * with * or #, which can change the settings of the line. Emergency numbers are short: a4l is
 * not for emergency calls.
 *
 * <p>The call is kept by a process of its own (svc/modem/call_keeper.h), which shows the user a
 * button to hang up, and ends the call when this process ends. The number is never logged.
 */
final class HostCalls {
    private HostCalls() {}

    private static final String TAG = "acl.telephony";
    private static final Pattern NUMBER = Pattern.compile("\\+?[0-9]{1,20}");

    /** Is it an ACTION_CALL, with a modem to make it? */
    private static boolean takes(Intent intent) {
        return intent != null && Intent.ACTION_CALL.equals(intent.getAction())
                && HostTelephony.present();
    }

    /** An ACTION_CALL the app starts. False for another Intent, or with no modem. */
    static boolean call(Intent intent) {
        if (!takes(intent)) return false;
        place(intent.getData());
        return true;
    }

    /**
     * Throws the SecurityException that call would. For a start that goes on to the main
     * thread: the app that starts it is to get the exception.
     */
    static void enforce(Intent intent) {
        if (takes(intent)) enforce(HostBootstrap.sAppContext);
    }

    private static void enforce(Context c) {
        if (c == null || HostPermissions.check(android.Manifest.permission.CALL_PHONE,
                c.getPackageName()) != android.content.pm.PackageManager.PERMISSION_GRANTED) {
            throw new SecurityException("Making a call: the user has not allowed "
                    + android.Manifest.permission.CALL_PHONE);
        }
    }

    static void place(Uri address) {
        final Context c = HostBootstrap.sAppContext;
        enforce(c);
        final String part = address == null || !"tel".equalsIgnoreCase(address.getScheme())
                ? null : address.getSchemeSpecificPart();
        final String number = part == null ? "" : part.replaceAll("[ ().-]", "");
        final String refused = refuse(number);
        if (refused != null) {
            android.util.Log.w(TAG, "a call was refused: " + refused);
            return;
        }
        if (!ModemBridge.startCall(number, label(c)))
            android.util.Log.w(TAG, "a call was not made: one goes on, or it did not start");
    }

    private static String refuse(String number) {
        if (!NUMBER.matcher(number).matches()) return "not a phone number";
        if (SmsSender.isShort(number)) return "a short number";
        if (HostTelephony.serviceNow() != ServiceState.STATE_IN_SERVICE) return "no service";
        if (HostTelephony.callNow() != TelephonyManager.CALL_STATE_IDLE) return "there is one";
        return null;
    }

    private static String label(Context c) {
        try {
            final CharSequence s = c.getApplicationInfo().loadLabel(c.getPackageManager());
            if (s != null && s.length() > 0) return s.toString();
        } catch (RuntimeException e) {
            // named by its package
        }
        return c.getPackageName();
    }
}
