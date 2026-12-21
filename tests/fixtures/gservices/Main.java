// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture. No GPL-3.0 sources.
//
// The Gservices provider between apps. One dex for three apps; GSV_PART says which part this
// run plays, and the harness reads "GSV: <part> ok" or "GSV: FAIL <what>" from the log.
//
//   write   the app with Play services' package name: writes values, changes some
//   read    an app that asks for the read permission: reads by key and by prefix, may not write
//   none    an app that does not ask for it: reads nothing
package com.acl.gsv;

import android.app.Activity;
import android.app.Application;
import android.content.ContentResolver;
import android.content.ContentValues;
import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;
import android.util.Log;
import java.util.TreeMap;

public class Main extends Activity {
    static final Uri BASE = Uri.parse("content://com.google.android.gsf.gservices");

    static void say(String s) {
        Log.i("acl", "GSV: " + s);
    }

    // The rows of a query as key=value pairs in key order, or null for no cursor.
    static String rows(ContentResolver r, String path, String... args) {
        final Uri uri = path == null ? BASE : Uri.withAppendedPath(BASE, path);
        try (Cursor c = r.query(uri, null, null, args, null)) {
            if (c == null) return null;
            final TreeMap<String, String> m = new TreeMap<>();
            while (c.moveToNext()) m.put(c.getString(0), c.getString(1));
            return m.toString();
        }
    }

    static boolean same(String what, String got, String want) {
        if (want == null ? got == null : want.equals(got)) return true;
        say("FAIL " + what + ": " + got);
        return false;
    }

    /** The owner's part, in its Application: a background run has no Activity. */
    public static class App extends Application {
        @Override public void onCreate() {
            super.onCreate();
            if (!"write".equals(System.getenv("GSV_PART"))) return;
            try {
                final ContentResolver r = getContentResolver();
                final ContentValues all = new ContentValues();
                all.put("android_id", "4242");
                all.put("finsky.a", "1");
                all.put("finsky.b", "2");
                all.put("finsky", "bare");
                all.put("other", "x");
                r.update(Uri.withAppendedPath(BASE, "main"), all, null, null);
                final ContentValues diff = new ContentValues();
                diff.putNull("finsky.b");
                diff.put("late", "3");
                r.update(Uri.withAppendedPath(BASE, "main_diff"), diff, null, null);
                final ContentValues odd = new ContentValues();
                odd.put("nowhere", "1");
                r.update(Uri.withAppendedPath(BASE, "elsewhere"), odd, null, null);
                if (same("after the writes", rows(r, "prefix", ""),
                        "{android_id=4242, finsky=bare, finsky.a=1, late=3, other=x}"))
                    say("write ok");
            } catch (RuntimeException e) {
                say("FAIL write: " + e);
            }
        }
    }

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        final String part = System.getenv("GSV_PART");
        final ContentResolver r = getContentResolver();
        try {
            boolean ok;
            if ("read".equals(part)) {
                ok = same("keys", rows(r, null, "android_id", "missing", "late"),
                                "{android_id=4242, late=3}")
                        && same("prefixes", rows(r, "prefix", "finsky.", "oth", "finsky."),
                                "{finsky.a=1, other=x}")
                        && same("no arguments", rows(r, null), "{}");
                boolean refused = false;
                try {
                    final ContentValues v = new ContentValues();
                    v.put("android_id", "1");
                    r.update(Uri.withAppendedPath(BASE, "main_diff"), v, null, null);
                } catch (SecurityException e) {
                    refused = true;
                }
                if (ok && !refused) say("FAIL another app's write was not refused");
                ok = ok && refused
                        && same("after the refused write", rows(r, null, "android_id"),
                                "{android_id=4242}");
            } else {
                final String got = rows(r, null, "android_id");
                ok = got == null || "{}".equals(got);
                if (!ok) say("FAIL an app without the permission read " + got);
            }
            if (ok) say(part + " ok");
        } catch (RuntimeException e) {
            say("FAIL " + part + ": " + e);
        }
        finish();
    }
}
