// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l; android.telephony.SmsManager's results as the Android SDK documents
// them; the limit and the table of short codes are AOSP's (SmsUsageMonitor's defaults,
// framework-res's sms_short_codes, Apache-2.0). No GPL-3.0 sources.
package org.acl.internal;

import android.app.Activity;
import android.app.PendingIntent;
import android.content.Context;
import android.content.Intent;
import android.telephony.ServiceState;
import android.telephony.SmsManager;
import java.util.ArrayDeque;
import java.util.List;
import java.util.Map;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.regex.Pattern;
import java.util.regex.PatternSyntaxException;

/**
 * SMS an app sends with SmsManager, by the host's modem. Sending costs money and reaches other
 * people, so:
 *
 * <ul>
 *   <li>the user has to let the app send ({@code sms-send}, HostPermissions), which is asked
 *       about each time; without it the app gets a SecurityException, as on Android;
 *   <li>a process of the app sends 30 SMS a minute at most, each part of a long text counted.
 *       Android asks the user beyond that; here they fail with RESULT_ERROR_LIMIT_EXCEEDED;
 *   <li>a short number, which can be a paid service, fails with
 *       RESULT_ERROR_SHORT_CODE_NOT_ALLOWED. Android asks the user about these too.
 * </ul>
 *
 * <p>Messages go one after another, on a thread of their own. None is tried again: one that
 * failed may have been sent. Numbers and texts are never logged.
 */
final class SmsSender {
    private SmsSender() {}

    private static final String TAG = "acl.telephony";
    private static final int MAX_IN_PERIOD = 30;
    private static final long PERIOD_MS = 60_000;
    private static final int MAX_AWAITING = 256;  // as many as there are message references

    private static final Pattern NUMBER = Pattern.compile("\\+?[0-9]{1,20}");
    private static final int SHORT_DIGITS = 6;

    private static final class Message {
        String number, text, center;
        List<PendingIntent> sent, delivered;
    }

    private static final ArrayDeque<Long> sTimes = new ArrayDeque<>();  // guarded by itself
    private static final ArrayDeque<Message> sQueue = new ArrayDeque<>();  // guarded by itself
    private static Thread sThread;  // guarded by sQueue
    private static final AtomicInteger sNextReport = new AtomicInteger(1);
    // Whom to tell of a report, by its id. One that does not come makes room in the end.
    private static final Map<Integer, List<PendingIntent>> sAwaiting =
            java.util.Collections.synchronizedMap(
                    new java.util.LinkedHashMap<Integer, List<PendingIntent>>() {
                        @Override protected boolean removeEldestEntry(
                                Map.Entry<Integer, List<PendingIntent>> e) {
                            return size() > MAX_AWAITING;
                        }
                    });

    static void send(String number, String center, List<String> parts, List<PendingIntent> sent,
            List<PendingIntent> delivered) {
        final Context c = HostBootstrap.sAppContext;
        if (c == null || HostPermissions.check(android.Manifest.permission.SEND_SMS,
                c.getPackageName()) != android.content.pm.PackageManager.PERMISSION_GRANTED) {
            throw new SecurityException("Sending SMS message: the user has not allowed "
                    + android.Manifest.permission.SEND_SMS);
        }
        final Message m = new Message();
        m.number = number == null ? "" : number.replaceAll("[ ().-]", "");
        m.center = center == null ? "" : center.replaceAll("[ ().-]", "");
        final StringBuilder text = new StringBuilder();
        for (String part : parts) if (part != null) text.append(part);
        m.text = text.toString();
        m.sent = sent == null ? java.util.Collections.<PendingIntent>emptyList()
                : new java.util.ArrayList<>(sent);
        m.delivered = delivered == null ? java.util.Collections.<PendingIntent>emptyList()
                : new java.util.ArrayList<>(delivered);
        final int refused = refuse(m, parts.size());
        if (refused != 0) {
            android.util.Log.w(TAG, "an SMS was refused: result " + refused);
            tell(m.sent, refused, null);
            return;
        }
        synchronized (sQueue) {
            sQueue.add(m);  // as many as the limit lets through
            if (sThread == null) {
                sThread = new Thread(SmsSender::run, "acl-sms-send");
                sThread.setDaemon(true);
                sThread.start();
            }
        }
    }

    static void cannotSendData(PendingIntent sent) {
        android.util.Log.w(TAG, "SMS with data are not sent");
        tell(java.util.Collections.singletonList(sent), SmsManager.RESULT_REQUEST_NOT_SUPPORTED,
                null);
    }

    // SmsManager.RESULT_* for a message that is not to be sent, or 0.
    private static int refuse(Message m, int parts) {
        // A NUL would end the text in D-Bus.
        if (!NUMBER.matcher(m.number).matches() || m.text.isEmpty() || m.text.indexOf('\0') >= 0
                || !(m.center.isEmpty() || NUMBER.matcher(m.center).matches())) {
            return SmsManager.RESULT_INVALID_ARGUMENTS;
        }
        if (isShort(m.number)) return SmsManager.RESULT_ERROR_SHORT_CODE_NOT_ALLOWED;
        final int service = HostTelephony.serviceNow();
        if (service == ServiceState.STATE_POWER_OFF) return SmsManager.RESULT_ERROR_RADIO_OFF;
        if (service != ServiceState.STATE_IN_SERVICE) return SmsManager.RESULT_ERROR_NO_SERVICE;
        final int count = Math.max(parts, SmsPdu.count(m.text));
        final long now = android.os.SystemClock.elapsedRealtime();
        synchronized (sTimes) {
            while (!sTimes.isEmpty() && now - sTimes.peek() >= PERIOD_MS) sTimes.remove();
            if (sTimes.size() + count > MAX_IN_PERIOD)
                return SmsManager.RESULT_ERROR_LIMIT_EXCEEDED;
            for (int i = 0; i < count; i++) sTimes.add(now);
        }
        return 0;
    }

    // Up to six digits in any country, and what Android's table lists for this one: some have
    // longer ones.
    private static boolean isShort(String number) {
        final String digits = number.startsWith("+") ? number.substring(1) : number;
        if (digits.length() <= SHORT_DIGITS) return true;
        if (digits.length() != number.length()) return false;
        final String country = HostTelephony.countryNow();
        final android.content.res.Resources r = android.content.res.Resources.getSystem();
        final int id = r.getIdentifier("sms_short_codes", "xml", "android");
        if (id == 0 || country.isEmpty()) return false;
        try (android.content.res.XmlResourceParser x = r.getXml(id)) {
            for (int e = x.next(); e != org.xmlpull.v1.XmlPullParser.END_DOCUMENT; e = x.next()) {
                if (e != org.xmlpull.v1.XmlPullParser.START_TAG
                        || !"shortcode".equals(x.getName())
                        || !country.equals(x.getAttributeValue(null, "country"))) continue;
                for (String kind : new String[] {"pattern", "premium"}) {
                    final String p = x.getAttributeValue(null, kind);
                    if (p != null && Pattern.matches(p, digits)) return true;
                }
            }
        } catch (org.xmlpull.v1.XmlPullParserException | java.io.IOException
                | PatternSyntaxException e) {
            android.util.Log.w(TAG, "the table of short codes could not be read", e);
        }
        return false;
    }

    private static void run() {
        while (true) {
            final Message m;
            synchronized (sQueue) {
                m = sQueue.poll();
                if (m == null) {
                    sThread = null;
                    return;
                }
            }
            int id = 0;
            for (PendingIntent p : m.delivered) {
                if (p == null) continue;
                id = sNextReport.getAndIncrement();
                sAwaiting.put(id, m.delivered);  // before the send: a report can be faster
                break;
            }
            final int got = ModemBridge.sendSms(m.number, m.text, m.center, id);
            if (got != ModemBridge.SMS_SENT) sAwaiting.remove(id);
            tell(m.sent, got == ModemBridge.SMS_SENT ? Activity.RESULT_OK
                    : got == ModemBridge.SMS_NO_MODEM ? SmsManager.RESULT_ERROR_NO_SERVICE
                    : SmsManager.RESULT_ERROR_GENERIC_FAILURE, null);
        }
    }

    /** The network's report on a message sent here. */
    static void report(int id, String number, String time, String discharge, int reference,
            int status) {
        // From 0x20 to 0x3f the network is still trying, and will report again.
        final boolean last = status < 0x20 || status >= 0x40;
        final List<PendingIntent> to = last ? sAwaiting.remove(id) : sAwaiting.get(id);
        if (to == null) return;
        final Intent with = new Intent();
        try {
            with.putExtra("pdu", SmsPdu.report(number, time, discharge, reference, status));
            with.putExtra("format", android.telephony.SmsMessage.FORMAT_3GPP);
        } catch (com.android.internal.telephony.EncodeException | RuntimeException e) {
            android.util.Log.w(TAG, "a report without its PDU: " + e.getClass().getName());
        }
        tell(to, Activity.RESULT_OK, with);
    }

    private static void tell(List<PendingIntent> intents, int result, Intent with) {
        for (PendingIntent p : intents) {
            if (p == null) continue;
            try {
                p.send(HostBootstrap.sAppContext, result, with);
            } catch (PendingIntent.CanceledException e) {
                // the app does not want to know any more
            }
        }
    }
}
