// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture. No GPL-3.0 sources.
//
// An app that receives SMS by a receiver it registers and by one in its manifest, and logs
// what Android's own SmsMessage reads from each, for run_sms_app_test.py. The text is logged
// in Base64, so that the test can tell a4l's own log from it.
package com.acl.sms;

import android.app.Activity;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.os.Bundle;
import android.provider.Telephony;
import android.telephony.SmsMessage;
import android.util.Base64;
import android.util.Log;
import java.nio.charset.StandardCharsets;

public class Main extends Activity {
    static void say(String what) { Log.i("acl.sms", "SMS: " + what); }

    static void read(String who, Intent i) {
        final SmsMessage[] parts = Telephony.Sms.Intents.getMessagesFromIntent(i);
        final StringBuilder text = new StringBuilder();
        for (SmsMessage m : parts) text.append(m.getMessageBody());
        say(who + " parts=" + parts.length + " from=" + parts[0].getOriginatingAddress()
                + " time=" + parts[0].getTimestampMillis() + " text="
                + Base64.encodeToString(text.toString().getBytes(StandardCharsets.UTF_8),
                        Base64.NO_WRAP));
    }

    /** The one the manifest declares. */
    public static class Declared extends BroadcastReceiver {
        @Override public void onReceive(Context c, Intent i) { read("declared", i); }
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        registerReceiver(new BroadcastReceiver() {
            @Override public void onReceive(Context c, Intent i) { read("registered", i); }
        }, new IntentFilter(Telephony.Sms.Intents.SMS_RECEIVED_ACTION));
        say("ready " + checkSelfPermission("android.permission.RECEIVE_SMS"));
    }
}
