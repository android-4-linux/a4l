// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; java.util.zip as the Java SE documentation describes
// it. No GPL-3.0 sources.
//
// For the inflate-bounds test. Inflater.inflate(b, off, len) may write only the bytes it
// returns: an app can inflate into part of an array that holds other data. The chunk inflate
// a4l's zlib is built with writes beyond them, so a4l puts a scratch buffer in front of it
// (tools/aosp/patches/external-zlib-chunk-inflate.patch); this checks what the app sees.
// Logs "INFLATE: <name> ok" or "INFLATE: <name> FAIL <what>", then "INFLATE: done".
package com.acl.inflate;

import android.app.Activity;
import android.os.Bundle;
import android.util.Log;
import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.util.Arrays;
import java.util.zip.Deflater;
import java.util.zip.GZIPInputStream;
import java.util.zip.GZIPOutputStream;
import java.util.zip.Inflater;

public class Main extends Activity {
    private static final byte GUARD = 0x11;
    private static final int PAD = 96;

    /** A megabyte that deflates well and has long and short matches. */
    private static byte[] sample() {
        byte[] b = new byte[1 << 20];
        long x = 12345;
        for (int i = 0; i < b.length; i++) {
            x = x * 6364136223846793005L + 1442695040888963407L;
            int r = (int) (x >>> 33);
            if (i >= 4096 && (r & 7) != 0) {
                b[i] = b[i - 1 - (r >>> 3) % 4096];  // a match somewhere in the window
            } else {
                b[i] = (byte) ('a' + (r >>> 8) % 16);
            }
        }
        return b;
    }

    private static byte[] deflate(byte[] in, byte[] dictionary) {
        Deflater d = new Deflater(6);
        if (dictionary != null) d.setDictionary(dictionary);
        d.setInput(in);
        d.finish();
        byte[] o = new byte[in.length + 4096];
        int n = 0;
        while (!d.finished()) n += d.deflate(o, n, o.length - n);
        d.end();
        return Arrays.copyOf(o, n);
    }

    /**
     * Inflates {@code z} into the middle of a guarded array, {@code step} bytes a call, and
     * says what is wrong, or null. After each call every byte outside what was returned so far
     * must still be the guard.
     */
    private static String bounded(byte[] z, byte[] raw, int step, byte[] dictionary)
            throws Exception {
        byte[] out = new byte[PAD + raw.length + PAD];
        Arrays.fill(out, GUARD);
        Inflater in = new Inflater();
        in.setInput(z);
        int n = 0;
        while (!in.finished()) {
            int len = Math.min(step, raw.length + PAD / 2 - n);
            int k = in.inflate(out, PAD + n, len);
            if (k == 0 && in.needsDictionary()) {
                if (dictionary == null) return "wants a dictionary";
                in.setDictionary(dictionary);
                continue;
            }
            if (k < 0 || k > len) return "returned " + k + " of " + len;
            n += k;
            if (n > raw.length) return "more bytes than went in";
            int end = Math.min(out.length, PAD + n + PAD);
            for (int j = PAD + n; j < end; j++) {
                if (out[j] != GUARD) return "byte " + (j - PAD - n) + " after the output written";
            }
            if (k == 0 && in.needsInput()) return "stopped at " + n;
        }
        long total = in.getBytesWritten();
        in.end();
        if (n != raw.length || total != raw.length) return n + " bytes, not " + raw.length;
        for (int j = 0; j < PAD; j++) {
            if (out[j] != GUARD) return "a byte before the output written";
        }
        for (int j = 0; j < n; j++) {
            if (out[PAD + j] != raw[j]) return "wrong byte at " + j;
        }
        for (int j = PAD + n; j < out.length; j++) {
            if (out[j] != GUARD) return "a byte after the output written";
        }
        return null;
    }

    private static void say(String name, String wrong) {
        Log.i("acl", wrong == null ? "INFLATE: " + name + " ok"
                : "INFLATE: " + name + " FAIL " + wrong);
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        try {
            byte[] raw = sample();
            byte[] z = deflate(raw, null);
            // One byte a call; a size that is no multiple of the copy width; a stream's usual
            // buffer; more than the scratch buffer's piece; and all of it at once.
            for (int step : new int[] {1, 17, 8192, 300000, raw.length + 64}) {
                byte[] part = step == 1 ? Arrays.copyOf(raw, 20000) : raw;
                byte[] zp = step == 1 ? deflate(part, null) : z;
                say("step-" + step, bounded(zp, part, step, null));
            }
            say("short", bounded(deflate(new byte[] {1, 2, 3}, null), new byte[] {1, 2, 3},
                    8192, null));
            byte[] dictionary = Arrays.copyOf(raw, 2048);
            byte[] tail = Arrays.copyOfRange(raw, 4096, 70000);
            say("dictionary", bounded(deflate(tail, dictionary), tail, 8192, dictionary));

            Inflater none = new Inflater();
            none.setInput(z);
            say("no-room", none.inflate(new byte[8], 4, 0) == 0 ? null : "wrote into no room");
            none.end();

            ByteArrayOutputStream gz = new ByteArrayOutputStream();
            try (GZIPOutputStream o = new GZIPOutputStream(gz)) {
                o.write(raw);
            }
            ByteArrayOutputStream back = new ByteArrayOutputStream();
            try (GZIPInputStream i = new GZIPInputStream(
                    new ByteArrayInputStream(gz.toByteArray()))) {
                byte[] buf = new byte[5000];
                for (int k; (k = i.read(buf)) > 0;) back.write(buf, 0, k);
            }
            say("gzip", Arrays.equals(raw, back.toByteArray()) ? null : "not what went in");
        } catch (Throwable t) {
            Log.i("acl", "INFLATE: FAIL " + t);
        }
        Log.i("acl", "INFLATE: done");
    }
}
