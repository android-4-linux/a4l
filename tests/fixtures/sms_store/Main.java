// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; Android SDK docs (android.provider.Telephony.Sms,
// Telephony.Threads, Telephony.MmsSms, ContentResolver). No GPL-3.0 sources.
//
// What a text message app does with Android's SMS store: writes each message it is given
// (SMS_DELIVER) to the inbox, lists the inbox, writes a message it
// sent, asks for a thread, lists the threads and one thread's messages, marks the inbox read
// and deletes its own message. Each step is logged with what came back, so the test can see
// the same steps as the default SMS app, as an app that may only read, and as one that may not.
package com.acl.smsstore;

import android.app.Activity;
import android.content.BroadcastReceiver;
import android.content.ContentValues;
import android.content.Context;
import android.content.Intent;
import android.database.ContentObserver;
import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.provider.Telephony;
import android.util.Log;
import android.view.View;

public class Main extends Activity {
    // The default SMS app's duty: write what it is given to the inbox.
    public static class Deliver extends BroadcastReceiver {
        @Override public void onReceive(Context c, Intent i) {
            for (android.telephony.SmsMessage m : Telephony.Sms.Intents.getMessagesFromIntent(i)) {
                final ContentValues v = new ContentValues();
                v.put("address", m.getOriginatingAddress());
                v.put("body", m.getMessageBody());
                v.put("date", m.getTimestampMillis());
                v.put("date_sent", m.getTimestampMillis());
                c.getContentResolver().insert(Telephony.Sms.Inbox.CONTENT_URI, v);
            }
        }
    }

    static final String TO = "+15550100";
    volatile int changes;

    static void log(String s) {
        Log.i("acl", "SMSSTORE: " + s);
    }

    private String rows(Uri uri, String[] projection, String sort) {
        final StringBuilder s = new StringBuilder();
        try (Cursor c = getContentResolver().query(uri, projection, null, null, sort)) {
            if (c == null) return "null";
            s.append("n=").append(c.getCount());
            while (c.moveToNext()) {
                s.append(" [");
                for (int i = 0; i < c.getColumnCount(); i++) {
                    s.append(i == 0 ? "" : "|").append(c.getColumnName(i)).append('=')
                            .append(c.isNull(i) ? "null" : c.getString(i));
                }
                s.append(']');
            }
        } catch (SecurityException e) {
            return "denied";
        }
        return s.toString();
    }

    private void steps() {
        final Uri sms = Telephony.Sms.CONTENT_URI;
        final Uri threads = Telephony.Threads.CONTENT_URI.buildUpon()
                .appendQueryParameter("simple", "true").build();
        final String[] thread = {"message_count", "snippet", "read"};
        getContentResolver().registerContentObserver(sms, true,
                new ContentObserver(new Handler(Looper.getMainLooper())) {
                    @Override public void onChange(boolean self) { changes++; }
                });
        log("inbox " + rows(Telephony.Sms.Inbox.CONTENT_URI,
                new String[] {"address", "body", "date", "read", "seen", "type"}, "date ASC"));
        log("threads " + rows(threads, thread, "date ASC"));

        final ContentValues v = new ContentValues();
        v.put("address", TO);
        v.put("body", "out one");
        v.put("date", 1700000000000L);
        final Uri made = getContentResolver().insert(Telephony.Sms.Sent.CONTENT_URI, v);
        final long id = Long.parseLong(made.getLastPathSegment());
        log("insert " + (id > 0 ? "row" : made.toString()));
        log("made " + rows(made, new String[] {"type", "read", "body", "creator"}, null));

        long own = -1;
        try (Cursor c = getContentResolver().query(made, new String[] {"thread_id"}, null, null,
                null)) {
            if (c != null && c.moveToFirst()) own = c.getLong(0);
        }
        // The same number, written another way.
        final long again = Telephony.Threads.getOrCreateThreadId(this, "+1 555-0100");
        log("thread same=" + (own == again) + " other="
                + (Telephony.Threads.getOrCreateThreadId(this, "+15550777") != again));
        log("threads " + rows(threads, thread, "date ASC"));
        log("conversation " + rows(Uri.withAppendedPath(Telephony.Threads.CONTENT_URI,
                Long.toString(again)), new String[] {"body", "transport_type", "m_type"}, null));
        log("recipients " + rows(Uri.parse("content://mms-sms/canonical-addresses"),
                new String[] {"address"}, "_id ASC"));

        final ContentValues read = new ContentValues();
        read.put("read", 1);
        log("update " + getContentResolver().update(Telephony.Sms.Inbox.CONTENT_URI, read,
                "read=0", null));
        log("delete " + getContentResolver().delete(made, null, null));
        log("obsolete " + getContentResolver().delete(
                Uri.parse("content://mms-sms/conversations/obsolete"), null, null));
        log("threads " + rows(threads, thread, "date ASC"));
        log("mms " + rows(Telephony.Mms.CONTENT_URI, null, null));
        new Handler(Looper.getMainLooper()).postDelayed(new Runnable() {
            @Override public void run() {
                log("changes=" + (changes > 0));
                log("done");
            }
        }, 300);
    }

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        final View v = new View(this);
        v.setBackgroundColor(0xFF203040);
        setContentView(v);
        v.postDelayed(new Runnable() {
            @Override public void run() {
                new Thread(new Runnable() {
                    @Override public void run() {
                        try {
                            steps();
                        } catch (Throwable t) {
                            log("FAIL " + Log.getStackTraceString(t).replace('\n', '|'));
                            log("done");
                        }
                    }
                }).start();
            }
        }, 2500);  // after the messages the modem held have been given
    }
}
