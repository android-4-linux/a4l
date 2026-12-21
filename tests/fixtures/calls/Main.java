// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture. No GPL-3.0 sources.
//
// An app that follows the phone's calls in each way Android has, and logs what it is told, for
// run_calls_app_test.py: a TelephonyCallback, the older PhoneStateListener, a receiver for
// PHONE_STATE in its manifest, and TelecomManager and TelephonyManager asked each time.
package com.acl.calls;

import android.app.Activity;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.os.Bundle;
import android.telecom.TelecomManager;
import android.telephony.PhoneStateListener;
import android.telephony.TelephonyCallback;
import android.telephony.TelephonyManager;
import android.util.Log;

public class Main extends Activity {
    // Kept here: Android holds both weakly.
    private final Watch mWatch = new Watch();
    private Old mOld;
    private TelephonyManager mPhone;
    private TelecomManager mTelecom;

    static void say(String what) { Log.i("acl.calls", "CALL: " + what); }

    static String shown(String number) {
        return number == null || number.isEmpty() ? "nobody" : number;
    }

    /** The one the manifest declares. */
    public static class Declared extends BroadcastReceiver {
        @Override public void onReceive(Context c, Intent i) {
            say("broadcast " + i.getStringExtra(TelephonyManager.EXTRA_STATE) + " from "
                    + shown(i.getStringExtra(TelephonyManager.EXTRA_INCOMING_NUMBER)));
        }
    }

    private final class Watch extends TelephonyCallback
            implements TelephonyCallback.CallStateListener {
        @Override public void onCallStateChanged(int state) {
            say("callback " + state);
            say("asked " + mPhone.getCallState() + "/" + mPhone.getCallStateForSubscription()
                    + " in call " + mTelecom.isInCall()
                    + " accounts " + mTelecom.getCallCapablePhoneAccounts().size());
        }
    }

    private static final class Old extends PhoneStateListener {
        @Override public void onCallStateChanged(int state, String number) {
            say("listener " + state + " from " + shown(number));
        }
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        mPhone = getSystemService(TelephonyManager.class);
        mTelecom = getSystemService(TelecomManager.class);
        mOld = new Old();
        // Made for Android 12 or later: the call state needs READ_PHONE_STATE.
        try {
            mPhone.registerTelephonyCallback(getMainExecutor(), mWatch);
            mPhone.listen(mOld, PhoneStateListener.LISTEN_CALL_STATE);
        } catch (SecurityException e) {
            say("denied " + e.getMessage());
        }
        say("ready " + checkSelfPermission("android.permission.READ_CALL_LOG"));
    }
}
