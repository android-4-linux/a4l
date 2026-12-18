// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture. No GPL-3.0 sources.
//
// An app that sends SMS with SmsManager, one after another, and logs the results it is told of,
// for run_sms_send_app_test.py. The result of a send comes to a receiver it registers, that of
// a delivery to one in its manifest.
package com.acl.smssend;

import android.app.Activity;
import android.app.PendingIntent;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.os.Bundle;
import android.telephony.SmsManager;
import android.telephony.SmsMessage;
import android.util.Log;
import java.util.ArrayList;
import java.util.concurrent.LinkedBlockingQueue;
import java.util.concurrent.TimeUnit;

public class Main extends Activity {
    static final String SENT = "com.acl.smssend.SENT", DELIVERED = "com.acl.smssend.DELIVERED";
    static final String TO = "+15555550100";
    static final LinkedBlockingQueue<String> results = new LinkedBlockingQueue<>();
    private int mRequest;

    static void say(String what) { Log.i("acl.smssend", "SEND: " + what); }

    /** The one the manifest declares. */
    public static class Delivered extends BroadcastReceiver {
        @Override public void onReceive(Context c, Intent i) {
            final byte[] pdu = i.getByteArrayExtra("pdu");
            final SmsMessage m = pdu == null ? null
                    : SmsMessage.createFromPdu(pdu, i.getStringExtra("format"));
            say("delivered " + i.getStringExtra("what") + " result=" + getResultCode()
                    + (m == null ? " no pdu" : " report=" + m.isStatusReportMessage()
                            + " status=" + m.getStatus()));
        }
    }

    private PendingIntent intent(String action, String what) {
        return PendingIntent.getBroadcast(this, mRequest++,
                new Intent(action).setPackage(getPackageName()).putExtra("what", what),
                PendingIntent.FLAG_MUTABLE);
    }

    private String result() {
        try {
            return results.poll(10, TimeUnit.SECONDS);
        } catch (InterruptedException e) {
            return null;
        }
    }

    private void text(String what, String to, String text, boolean report) {
        SmsManager.getDefault().sendTextMessage(to, null, text, intent(SENT, what),
                report ? intent(DELIVERED, what) : null);
        say("sent " + result());
    }

    private void run() {
        try {
            text("plain", TO, "a plain one", true);
        } catch (SecurityException e) {
            say("not allowed");
            return;
        }
        text("later", "(555) 555-0100", "reported later \uD83D\uDE00", true);
        final SmsManager sms = getSystemService(SmsManager.class);
        final StringBuilder b = new StringBuilder();
        for (int i = 0; i < 50; i++) b.append("part ").append(i).append(' ');
        final ArrayList<String> parts = sms.divideMessage(b.toString());
        final ArrayList<PendingIntent> sent = new ArrayList<>();
        for (int i = 0; i < parts.size(); i++) sent.add(intent(SENT, "part" + i));
        sms.sendMultipartTextMessage(TO, null, parts, sent, null);
        for (int i = 0; i < parts.size(); i++) say("sent " + result());
        text("failing", "+15555550199", "this one fails", true);
        text("short", "12345", "a paid service", false);
        text("words", "a friend", "no number", false);
        sms.sendDataMessage(TO, null, (short) 5000, new byte[] {1, 2}, intent(SENT, "data"), null);
        say("sent " + result());
        // The plain one, the one reported later, three parts and the one that failed: 6 of 30.
        for (int i = 6; i < 30; i++)
            sms.sendTextMessage(TO, null, "one of many", null, null);
        text("one too many", TO, "one of many", false);
        say("done");
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        registerReceiver(new BroadcastReceiver() {
            @Override public void onReceive(Context c, Intent i) {
                results.add(i.getStringExtra("what") + " result=" + getResultCode());
            }
        }, new IntentFilter(SENT));
        new Thread(this::run).start();
    }
}
