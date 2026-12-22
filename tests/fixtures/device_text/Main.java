// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test app; Android public API usage. No GPL-3.0 sources.
//
// A check of text messages on a real modem: receiving, replying, a long text, a delivery report.
// Built by tools/build-fixture-apk.py; what to look for is in docs/device-checks.md.
package com.acl.smsin;

import android.app.Activity;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.graphics.Color;
import android.os.Bundle;
import android.provider.Telephony;
import android.telephony.SmsMessage;
import android.util.Log;
import android.view.Gravity;
import android.app.PendingIntent;
import android.telephony.SmsManager;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.TextView;

// Waits for a text message and says that one came. Neither the sender nor the text is
// logged: only their lengths. Both are shown on the screen, for the person holding it.
public class Main extends Activity {
    static final String SENT = "com.acl.smsin.SENT";
    static final String DELIVERED = "com.acl.smsin.DELIVERED";
    static final String REPLY =
            "Hello from a4l on the PinePhone Pro \uD83D\uDC4B\uD83D\uDE00\uD83D\uDCF1";
    // About 400 characters: three parts as plain text.
    static final String LONG = "Long text from a4l. " + new String(new char[19]).replace("\0",
            "The quick brown fox jumps. ") .trim() + " End of the long text.";
    TextView view;
    Button reply, longer;
    boolean wantLong;
    String last;
    int count;

    void send() {
        if (last == null) return;
        try {
            final PendingIntent sent = PendingIntent.getBroadcast(this, 1,
                    new Intent(SENT).setPackage(getPackageName()), PendingIntent.FLAG_MUTABLE);
            if (wantLong) {
                final SmsManager sms = SmsManager.getDefault();
                final java.util.ArrayList<String> parts = sms.divideMessage(LONG);
                final java.util.ArrayList<PendingIntent> each = new java.util.ArrayList<>();
                for (int i = 0; i < parts.size(); i++) each.add(sent);
                sms.sendMultipartTextMessage(last, null, parts, each, null);
                say("long reply handed over, text-length=" + LONG.length() + " parts="
                        + parts.size());
            } else {
                // With a report on its delivery asked for.
                SmsManager.getDefault().sendTextMessage(last, null, REPLY, sent,
                        PendingIntent.getBroadcast(this, 2, new Intent(DELIVERED)
                                .setPackage(getPackageName()), PendingIntent.FLAG_MUTABLE));
                say("reply handed over, text-length=" + REPLY.length());
            }
            reply.setText("Sending...");
        } catch (SecurityException e) {
            say("reply not allowed");
            reply.setText("Sending was refused");
        }
    }

    static void say(String what) { Log.i("acl", "SMSIN: " + what); }

    void show(String s) { view.setText(s); }

    void listen() {
        registerReceiver(new BroadcastReceiver() {
            @Override public void onReceive(Context c, Intent i) {
                final SmsMessage[] parts = Telephony.Sms.Intents.getMessagesFromIntent(i);
                final StringBuilder text = new StringBuilder();
                for (SmsMessage m : parts) text.append(m.getMessageBody());
                final String from = parts.length > 0 ? parts[0].getOriginatingAddress() : "";
                count++;
                say("received " + count + " parts=" + parts.length + " from-length="
                        + (from == null ? -1 : from.length()) + " text-length=" + text.length()
                        + " same-as-long-reply=" + LONG.contentEquals(text));
                show("Text " + count + " received\n\nFrom: " + from + "\n\n" + text);
                last = from;
                reply.setText("Reply with emoji");
                reply.setVisibility(android.view.View.VISIBLE);
            longer.setVisibility(android.view.View.VISIBLE);
            }
        }, new IntentFilter(Telephony.Sms.Intents.SMS_RECEIVED_ACTION));
        registerReceiver(new BroadcastReceiver() {
            @Override public void onReceive(Context c, Intent i) {
                say("reply result=" + getResultCode());
                reply.setText(getResultCode() == RESULT_OK ? "Reply sent" : "Reply failed ("
                        + getResultCode() + ")");
            }
        }, new IntentFilter(SENT));
        registerReceiver(new BroadcastReceiver() {
            @Override public void onReceive(Context c, Intent i) {
                final byte[] pdu = i.getByteArrayExtra("pdu");
                String status = "none";
                try {
                    if (pdu != null) status = "" + android.telephony.SmsMessage.createFromPdu(
                            pdu, i.getStringExtra("format")).getStatus();
                } catch (RuntimeException e) {
                    status = "unreadable";
                }
                say("delivery report result=" + getResultCode() + " pdu-length="
                        + (pdu == null ? -1 : pdu.length) + " status=" + status);
                reply.setText(reply.getText() + ", delivered");
            }
        }, new IntentFilter(DELIVERED));
        say("listening");
        show("Waiting for a text message.\n\nSend one to this phone's number.");
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        view = new TextView(this);
        view.setTextSize(13);
        view.setMovementMethod(new android.text.method.ScrollingMovementMethod());
        view.setTextColor(Color.WHITE);
        view.setBackgroundColor(0xFF203050);
        view.setGravity(Gravity.CENTER);
        view.setPadding(40, 40, 40, 40);
        reply = new Button(this);
        reply.setTextSize(22);
        reply.setVisibility(android.view.View.GONE);
        reply.setOnClickListener(v -> {
            wantLong = false;
            if (checkSelfPermission("android.permission.SEND_SMS") == 0) send();
            else requestPermissions(new String[] {"android.permission.SEND_SMS"}, 2);
        });
        longer = new Button(this);
        longer.setTextSize(22);
        longer.setText("Reply with a long text");
        longer.setVisibility(android.view.View.GONE);
        longer.setOnClickListener(v -> {
            wantLong = true;
            if (checkSelfPermission("android.permission.SEND_SMS") == 0) send();
            else requestPermissions(new String[] {"android.permission.SEND_SMS"}, 2);
        });
        final LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setBackgroundColor(0xFF203050);
        box.addView(view, new LinearLayout.LayoutParams(-1, 0, 1f));
        box.addView(reply, new LinearLayout.LayoutParams(-1, 220));
        box.addView(longer, new LinearLayout.LayoutParams(-1, 220));
        setContentView(box);
        final int have = checkSelfPermission("android.permission.RECEIVE_SMS");
        say("permission at start " + have);
        if (have == 0) {
            listen();
        } else {
            show("Asking for permission to read text messages.");
            requestPermissions(new String[] {"android.permission.RECEIVE_SMS"}, 1);
        }
    }

    @Override public void onRequestPermissionsResult(int code, String[] names, int[] results) {
        final boolean ok = results.length > 0 && results[0] == 0;
        if (code == 2) {
            say("send permission answer " + (ok ? "granted" : "refused"));
            if (ok) send();
            else reply.setText("Sending was refused");
            return;
        }
        say("permission answer " + (ok ? "granted" : "refused"));
        if (ok) listen();
        else show("Permission to read text messages was refused.");
    }
}
