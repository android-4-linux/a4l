// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture. No GPL-3.0 sources.
//
// An app that makes calls with TelecomManager.placeCall and with ACTION_CALL, answers one
// that rings, and ends them, for
// run_call_make_app_test.py. Each step waits for the state that the one before is to bring.
package com.acl.callmake;

import android.app.Activity;
import android.content.Intent;
import android.net.Uri;
import android.os.Bundle;
import android.telecom.TelecomManager;
import android.telephony.TelephonyManager;
import android.util.Log;

public class Main extends Activity {
    static final String TO = "tel:+1%20555-555-0100";
    private TelephonyManager mPhone;

    static void say(String what) { Log.i("acl.callmake", "MAKE: " + what); }

    private boolean until(int state) throws InterruptedException {
        for (int i = 0; i < 100; i++) {
            if (mPhone.getCallState() == state) return true;
            Thread.sleep(100);
        }
        say("state is " + mPhone.getCallState() + ", not " + state);
        return false;
    }

    private void run() {
        final TelecomManager telecom = getSystemService(TelecomManager.class);
        try {
            say("feature " + getPackageManager().hasSystemFeature(
                    "android.hardware.telephony.calling"));
            for (String no : new String[] {"tel:911", "tel:12345", "tel:*21*5555550100%23",
                    "tel:friend", "sip:+15555550100"}) {
                telecom.placeCall(Uri.parse(no), null);
            }
            say("nothing to end " + telecom.endCall());
            telecom.placeCall(Uri.parse(TO), null);
            if (!until(TelephonyManager.CALL_STATE_OFFHOOK)) return;
            say("calls");
            telecom.placeCall(Uri.parse(TO), null);  // one at a time
            say("ends " + telecom.endCall());
            if (!until(TelephonyManager.CALL_STATE_IDLE)) return;
            // Until the process of the first has gone, there is one.
            Thread.sleep(1500);
            telecom.acceptRingingCall();  // none rings
            say("answer me");
            if (!until(TelephonyManager.CALL_STATE_RINGING)) return;
            telecom.acceptRingingCall();
            if (!until(TelephonyManager.CALL_STATE_OFFHOOK)) return;
            say("answers, in call " + telecom.isInCall());
            say("ends " + telecom.endCall());
            if (!until(TelephonyManager.CALL_STATE_IDLE)) return;
            Thread.sleep(1500);
            startActivity(new Intent(Intent.ACTION_CALL, Uri.parse(TO)));
            if (!until(TelephonyManager.CALL_STATE_OFFHOOK)) return;
            say("calls again");
        } catch (SecurityException e) {
            say("not allowed");
            try {
                startActivity(new Intent(Intent.ACTION_CALL, Uri.parse(TO)));
                say("but allowed by ACTION_CALL");
            } catch (SecurityException again) {
                say("nor by ACTION_CALL");
            }
        } catch (InterruptedException e) {
            say("interrupted");
        }
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        mPhone = getSystemService(TelephonyManager.class);
        new Thread(this::run).start();
    }
}
