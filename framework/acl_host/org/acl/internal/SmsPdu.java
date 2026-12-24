// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l, from 3GPP TS 23.040 (the SMS-DELIVER TPDU, the concatenation
// header) and TS 23.038 (the alphabets); AOSP's GsmAlphabet (Apache-2.0) packs the septets.
// No GPL-3.0 sources.
package org.acl.internal;

import com.android.internal.telephony.EncodeException;
import com.android.internal.telephony.GsmAlphabet;
import java.io.ByteArrayOutputStream;
import java.nio.charset.StandardCharsets;
import java.time.OffsetDateTime;
import java.time.ZoneOffset;
import java.util.ArrayList;
import java.util.List;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * A received message as the PDUs it would have come in. ModemManager gives the sender, the
 * text and the time; an app is given PDUs, which android.telephony.SmsMessage reads.
 */
final class SmsPdu {
    private SmsPdu() {}

    // What one PDU holds, alone and with the header of a message in parts.
    private static final int SEPTETS = 160, PART_SEPTETS = 153;
    private static final int UNITS = 70, PART_UNITS = 67;  // UTF-16
    private static final int MAX_PARTS = 255;

    private static int sReference;

    /** {@code time} is ISO 8601; one that is not is taken as now. */
    static byte[][] deliver(String number, String text, String time) throws EncodeException {
        final boolean gsm = septets(text) >= 0;
        final List<String> parts = split(text, gsm);
        final int count = parts.size();
        final int reference;
        synchronized (SmsPdu.class) { reference = sReference++ & 0xff; }
        final byte[] from = address(number);
        final byte[] when = time(time);
        final byte[][] out = new byte[count][];
        for (int i = 0; i < count; i++) {
            final byte[] header = count == 1 ? null
                    : new byte[] {0, 3, (byte) reference, (byte) count, (byte) (i + 1)};
            final ByteArrayOutputStream pdu = new ByteArrayOutputStream();
            pdu.write(0);  // no service center address
            pdu.write(header == null ? 0x04 : 0x44);  // SMS-DELIVER, the last there is; header
            pdu.write(from, 0, from.length);
            pdu.write(0);  // protocol: plain SMS
            pdu.write(gsm ? 0x00 : 0x08);  // GSM 7-bit or UCS-2
            pdu.write(when, 0, when.length);
            final byte[] body;
            if (gsm) {  // its first byte is the count of septets, as the PDU wants it
                body = GsmAlphabet.stringToGsm7BitPackedWithHeader(parts.get(i), header, 0, 0);
            } else {
                final byte[] utf16 = parts.get(i).getBytes(StandardCharsets.UTF_16BE);
                final ByteArrayOutputStream b = new ByteArrayOutputStream();
                b.write(utf16.length + (header == null ? 0 : header.length + 1));
                if (header != null) {
                    b.write(header.length);
                    b.write(header, 0, header.length);
                }
                b.write(utf16, 0, utf16.length);
                body = b.toByteArray();
            }
            pdu.write(body, 0, body.length);
            out[i] = pdu.toByteArray();
        }
        return out;
    }

    /** How many SMS a text takes. */
    static int count(String text) { return split(text, septets(text) >= 0).size(); }

    /** The network's report on a sent message: an SMS-STATUS-REPORT. */
    static byte[] report(String number, String time, String discharge, int reference,
            int status) throws EncodeException {
        final ByteArrayOutputStream pdu = new ByteArrayOutputStream();
        pdu.write(0);     // no service center address
        pdu.write(0x06);  // SMS-STATUS-REPORT, the last there is
        pdu.write(reference);
        for (byte[] field : new byte[][] {address(number), time(time), time(discharge)})
            pdu.write(field, 0, field.length);
        pdu.write(status);
        return pdu.toByteArray();
    }

    // The text's length in the default GSM alphabet, or -1 where it has another character.
    private static int septets(String s) {
        return GsmAlphabet.countGsmSeptetsUsingTables(s, false, 0, 0);
    }

    // By whole characters: neither an emoji nor an escaped septet pair is cut in two.
    private static List<String> split(String text, boolean gsm) {
        final List<String> out = new ArrayList<>();
        if ((gsm ? septets(text) : text.length()) <= (gsm ? SEPTETS : UNITS)) {
            out.add(text);
            return out;
        }
        final int limit = gsm ? PART_SEPTETS : PART_UNITS;
        int start = 0;
        int used = 0;
        for (int i = 0; i < text.length();) {
            final int next = i + Character.charCount(text.codePointAt(i));
            final int cost = gsm ? septets(text.substring(i, next)) : next - i;
            if (used + cost > limit) {
                out.add(text.substring(start, i));
                if (out.size() == MAX_PARTS) return out;
                start = i;
                used = 0;
            }
            used += cost;
            i = next;
        }
        out.add(text.substring(start));
        return out;
    }

    private static final Pattern NUMBER = Pattern.compile("\\+?[0-9*#]{1,20}");

    // Length, type and value: a phone number in half-octets, or a name in septets.
    private static byte[] address(String number) throws EncodeException {
        final String bare = number.replaceAll("[ ().-]", "");
        final ByteArrayOutputStream out = new ByteArrayOutputStream();
        if (number.isEmpty() || NUMBER.matcher(bare).matches()) {
            final boolean international = bare.startsWith("+");
            final String digits = international ? bare.substring(1) : bare;
            out.write(digits.length());
            out.write(international ? 0x91 : 0x81);
            for (int i = 0; i < digits.length(); i += 2) {
                final int low = digit(digits.charAt(i));
                final int high = i + 1 < digits.length() ? digit(digits.charAt(i + 1)) : 0xf;
                out.write(high << 4 | low);
            }
            return out.toByteArray();
        }
        // A name has room for 11 septets.
        final StringBuilder name = new StringBuilder();
        int used = 0;
        for (int i = 0; i < number.length(); i++) {
            final String c = number.substring(i, i + 1);
            final int cost = septets(c);
            final String put = cost > 0 ? c : "?";
            if (used + Math.max(cost, 1) > 11) break;
            used += Math.max(cost, 1);
            name.append(put);
        }
        final byte[] packed = GsmAlphabet.stringToGsm7BitPacked(name.toString());
        out.write((used * 7 + 3) / 4);  // in half-octets
        out.write(0xd0);
        out.write(packed, 1, packed.length - 1);
        return out.toByteArray();
    }

    private static int digit(char c) { return c == '*' ? 0xa : c == '#' ? 0xb : c - '0'; }

    private static final Pattern TIME = Pattern.compile(
            "(\\d{4}-\\d\\d-\\d\\dT\\d\\d:\\d\\d:\\d\\d)(?:\\.\\d+)?"
            + "(?:Z|([+-]\\d\\d)(?::?(\\d\\d))?)?");

    /** ModemManager's time stamp as milliseconds since 1970, or -1 where it is not one. */
    static long millis(String iso) {
        final Matcher m = TIME.matcher(iso);
        if (!m.matches()) return -1;
        final String zone = m.group(2) == null ? "Z"
                : m.group(2) + ":" + (m.group(3) == null ? "00" : m.group(3));
        try {
            return OffsetDateTime.parse(m.group(1) + zone).toInstant().toEpochMilli();
        } catch (java.time.DateTimeException e) {
            return -1;
        }
    }

    // The service center's time stamp: seven swapped-digit bytes, the last the time zone in
    // quarters of an hour. ModemManager may give a zone by its hours alone.
    private static byte[] time(String iso) {
        OffsetDateTime t = null;
        final Matcher m = TIME.matcher(iso);
        if (m.matches()) {
            final String zone = m.group(2) == null ? "Z"
                    : m.group(2) + ":" + (m.group(3) == null ? "00" : m.group(3));
            try {
                t = OffsetDateTime.parse(m.group(1) + zone);
            } catch (java.time.DateTimeException e) {
                t = null;
            }
        }
        if (t == null) t = OffsetDateTime.now(ZoneOffset.UTC);
        final int quarters = t.getOffset().getTotalSeconds() / 900;
        final int zone = swapped(Math.abs(quarters)) | (quarters < 0 ? 0x08 : 0);
        return new byte[] {(byte) swapped(t.getYear() % 100), (byte) swapped(t.getMonthValue()),
            (byte) swapped(t.getDayOfMonth()), (byte) swapped(t.getHour()),
            (byte) swapped(t.getMinute()), (byte) swapped(t.getSecond()), (byte) zone};
    }

    private static int swapped(int n) { return (n % 10) << 4 | n / 10; }
}
