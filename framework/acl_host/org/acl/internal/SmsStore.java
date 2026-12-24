// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code. The URIs, columns and box numbers are those of
// android.provider.Telephony (Sms, Threads, MmsSms) as the Android SDK documents them; what a
// write by an app that is not the default SMS app does, and how a thread's row follows its
// messages, follow AOSP's TelephonyProvider (Apache-2.0), read for its behavior. No GPL-3.0
// sources.
package org.acl.internal;

import android.content.ContentProvider;
import android.content.ContentValues;
import android.database.Cursor;
import android.database.MatrixCursor;
import android.database.sqlite.SQLiteDatabase;
import android.net.Uri;
import java.io.File;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashSet;
import java.util.List;
import java.util.Set;
import java.util.TreeSet;
import java.util.regex.Pattern;

/**
 * Android's SMS store: the providers {@code sms} and {@code mms-sms}, and an empty {@code mms}.
 * On a phone they belong to the telephony provider, a system app a4l does not have. A messaging
 * app lists what it reads there, and as the default SMS app writes what it receives and sends.
 *
 * <p>The messages are in one SQLite file for every app of the user's,
 * {@code $XDG_DATA_HOME/a4l/telephony/mmssms.db}, in a directory no other user can enter. Each
 * app's process opens it for itself; SQLite's file locks keep two of them apart.
 *
 * <p>Reading needs READ_SMS (HostPermissions: the user's answer for the app, or the SMS role).
 * Only the app with the SMS role writes: another app's insert is answered with a row that is
 * not there and its update or delete with 0, as Android answers an app that is not the default
 * SMS app.
 *
 * <p>What is in the store is what the default SMS app wrote, as on Android: a4l gives it each
 * received message (HostSms), also those the modem held from before the app ran, and writes
 * none itself. The store keeps which of the modem's messages were given, as ModemManager
 * keeps a message until something deletes it and a4l deletes none.
 *
 * <p>There is no MMS: {@code mms} answers every read with no rows. A change made in one process
 * is not told to the observers in another. What a message says and who sent it are never logged.
 */
public final class SmsStore extends ContentProvider {
    static final String SMS = "sms", MMS_SMS = "mms-sms", MMS = "mms";

    private static final int VERSION = 1;
    // Telephony.TextBasedSmsColumns.MESSAGE_TYPE_*.
    private static final int INBOX = 1, SENT = 2, DRAFT = 3, OUTBOX = 4, FAILED = 5, QUEUED = 6;

    private static final List<String> SMS_COLUMNS = Arrays.asList(
            "_id", "thread_id", "address", "person", "date", "date_sent", "protocol", "read",
            "status", "type", "reply_path_present", "subject", "body", "service_center",
            "locked", "sub_id", "error_code", "creator", "seen");
    private static final Pattern NAME = Pattern.compile("[A-Za-z_][A-Za-z0-9_]*");

    private static final Object sLock = new Object();
    private static SQLiteDatabase sDb;  // guarded by sLock
    private static SmsStore sProvider;  // guarded by sLock

    static boolean serves(String authority) {
        return SMS.equals(authority) || MMS_SMS.equals(authority) || MMS.equals(authority);
    }

    /** The provider of this process, made when an app first asks for one of the authorities. */
    static SmsStore provider(android.content.Context context) {
        synchronized (sLock) {
            if (sProvider == null) {
                final android.content.pm.ProviderInfo info =
                        new android.content.pm.ProviderInfo();
                info.authority = SMS + ";" + MMS_SMS + ";" + MMS;
                info.name = SmsStore.class.getName();
                info.packageName = context.getPackageName();
                info.applicationInfo = context.getApplicationInfo();
                info.exported = true;
                final SmsStore cp = new SmsStore();
                cp.attachInfo(context, info);
                sProvider = cp;
                android.util.Log.i("acl", "provider sms, mms-sms, mms: a4l's SMS store");
            }
            return sProvider;
        }
    }

    @Override
    public boolean onCreate() {
        return true;
    }

    /** Where the broker keeps the SMS that came while the default SMS app did not run. */
    static File keptDir() {
        final File f = file();
        return f == null ? null : new File(f.getParentFile(), "kept");
    }

    private static File file() {
        String base = System.getenv("XDG_DATA_HOME");
        if (base == null || base.isEmpty()) {
            final String home = System.getenv("HOME");
            if (home == null || home.isEmpty()) return null;
            base = home + "/.local/share";
        }
        return new File(base, "a4l/telephony/mmssms.db");
    }

    // The database, opened and if new made. Null where there is no place for it.
    private static SQLiteDatabase db() {
        synchronized (sLock) {
            if (sDb != null) return sDb;
            final File f = file();
            if (f == null) return null;
            final File dir = f.getParentFile();
            try {
                if (!dir.isDirectory() && !dir.mkdirs() && !dir.isDirectory()) return null;
                android.system.Os.chmod(dir.getPath(), 0700);
                final SQLiteDatabase db = SQLiteDatabase.openOrCreateDatabase(f, null);
                android.system.Os.chmod(f.getPath(), 0600);
                // One at a time, also among processes: two may come to a new file together.
                db.beginTransaction();
                try {
                    if (db.getVersion() < VERSION) {
                        create(db);
                        db.setVersion(VERSION);
                    }
                    db.setTransactionSuccessful();
                } finally {
                    db.endTransaction();
                }
                sDb = db;
            } catch (android.system.ErrnoException | RuntimeException e) {
                android.util.Log.w("acl.telephony", "the SMS store could not be opened: "
                        + e.getClass().getName());
                return null;
            }
            return sDb;
        }
    }

    private static void create(SQLiteDatabase db) {
        db.execSQL("CREATE TABLE IF NOT EXISTS sms (_id INTEGER PRIMARY KEY AUTOINCREMENT,"
                + " thread_id INTEGER, address TEXT, person INTEGER, date INTEGER,"
                + " date_sent INTEGER DEFAULT 0, protocol INTEGER, read INTEGER DEFAULT 0,"
                + " status INTEGER DEFAULT -1, type INTEGER, reply_path_present INTEGER,"
                + " subject TEXT, body TEXT, service_center TEXT, locked INTEGER DEFAULT 0,"
                + " sub_id INTEGER DEFAULT -1, error_code INTEGER DEFAULT -1, creator TEXT,"
                + " seen INTEGER DEFAULT 0)");
        db.execSQL("CREATE INDEX IF NOT EXISTS sms_thread ON sms (thread_id, date)");
        db.execSQL("CREATE TABLE IF NOT EXISTS threads (_id INTEGER PRIMARY KEY AUTOINCREMENT,"
                + " date INTEGER DEFAULT 0, message_count INTEGER DEFAULT 0, recipient_ids TEXT,"
                + " snippet TEXT, snippet_cs INTEGER DEFAULT 0, read INTEGER DEFAULT 1,"
                + " archived INTEGER DEFAULT 0, type INTEGER DEFAULT 0, error INTEGER DEFAULT 0,"
                + " has_attachment INTEGER DEFAULT 0)");
        db.execSQL("CREATE TABLE IF NOT EXISTS canonical_addresses"
                + " (_id INTEGER PRIMARY KEY AUTOINCREMENT, address TEXT)");
        // The modem's messages that were given to the default SMS app.
        db.execSQL("CREATE TABLE IF NOT EXISTS a4l_held (hash TEXT PRIMARY KEY)");
    }

    private static boolean mayRead() {
        return HostPermissions.appHas(android.Manifest.permission.READ_SMS);
    }

    private static boolean mayWrite() {
        return HostPermissions.roleHeld(HostPermissions.ROLE_SMS);
    }

    private static SQLiteDatabase readable() {
        if (!mayRead()) {
            throw new SecurityException("Permission Denial: reading the SMS provider requires"
                    + " android.permission.READ_SMS");
        }
        return db();
    }

    // ---- the modem's messages ----

    private static String hash(String number, String text, String time) {
        try {
            final java.security.MessageDigest d =
                    java.security.MessageDigest.getInstance("SHA-256");
            d.update(number.getBytes(StandardCharsets.UTF_8));
            d.update((byte) 0);
            d.update(time.getBytes(StandardCharsets.UTF_8));
            d.update((byte) 0);
            final StringBuilder hex = new StringBuilder(64);
            for (byte b : d.digest(text.getBytes(StandardCharsets.UTF_8))) {
                hex.append(Character.forDigit((b >> 4) & 15, 16))
                        .append(Character.forDigit(b & 15, 16));
            }
            return hex.toString();
        } catch (java.security.NoSuchAlgorithmException e) {
            throw new IllegalStateException(e);
        }
    }

    // Marks the message. False: it was marked before.
    private static boolean hold(SQLiteDatabase db, String number, String text, String time) {
        final String h = hash(number, text, time);
        try (Cursor c = db.rawQuery("SELECT 1 FROM a4l_held WHERE hash=?", new String[] {h})) {
            if (c.moveToFirst()) return false;
        }
        final ContentValues v = new ContentValues();
        v.put("hash", h);
        db.insert("a4l_held", null, v);
        return true;
    }

    static final int GIVEN_NOW = 1, GIVEN_BEFORE = 0, NO_STORE = -1;

    /**
     * a4l is about to give this message to the default SMS app, which is to write it. Says
     * whether it was given before, so that one the modem still holds is given once. Called on
     * the modem service's thread.
     */
    static int give(String number, String text, String time) {
        final SQLiteDatabase db = db();
        if (db == null) return NO_STORE;
        try {
            db.beginTransaction();
            try {
                final boolean now = hold(db, number, text, time);
                db.setTransactionSuccessful();
                return now ? GIVEN_NOW : GIVEN_BEFORE;
            } finally {
                db.endTransaction();
            }
        } catch (RuntimeException e) {
            android.util.Log.w("acl.telephony", "the SMS store: " + e.getClass().getName());
            return NO_STORE;
        }
    }

    // ---- threads ----

    private static boolean isNumber(String s) {
        return s != null && Pattern.matches("[+0-9() .\\-*#]{3,}", s);
    }

    private static long addressId(SQLiteDatabase db, String address) {
        final boolean number = isNumber(address);
        try (Cursor c = db.rawQuery("SELECT _id, address FROM canonical_addresses", null)) {
            while (c.moveToNext()) {
                final String had = c.getString(1);
                if (address.equals(had) || (number && isNumber(had)
                        && android.telephony.PhoneNumberUtils.compare(address, had))) {
                    return c.getLong(0);
                }
            }
        }
        final ContentValues v = new ContentValues();
        v.put("address", address);
        return db.insert("canonical_addresses", null, v);
    }

    // The thread of the recipients, made where there is none. In the caller's transaction.
    private static long threadFor(SQLiteDatabase db, List<String> recipients) {
        final TreeSet<Long> ids = new TreeSet<>();
        for (String r : recipients) {
            if (r != null && !r.trim().isEmpty()) ids.add(addressId(db, r.trim()));
        }
        final StringBuilder key = new StringBuilder();
        for (long id : ids) key.append(key.length() == 0 ? "" : " ").append(id);
        try (Cursor c = db.rawQuery("SELECT _id FROM threads WHERE recipient_ids=?",
                new String[] {key.toString()})) {
            if (c.moveToFirst()) return c.getLong(0);
        }
        final ContentValues v = new ContentValues();
        v.put("recipient_ids", key.toString());
        v.put("date", System.currentTimeMillis());
        return db.insert("threads", null, v);
    }

    // The thread's row after its messages changed; a thread with none left goes.
    private static void updateThread(SQLiteDatabase db, long thread) {
        final String[] id = {Long.toString(thread)};
        long all;
        try (Cursor c = db.rawQuery("SELECT COUNT(*) FROM sms WHERE thread_id=?", id)) {
            c.moveToFirst();
            all = c.getLong(0);
        }
        if (all == 0) {
            db.delete("threads", "_id=?", id);
            return;
        }
        final String of = " FROM sms WHERE thread_id=?1";
        final String newest = of + " ORDER BY date DESC, _id DESC LIMIT 1)";
        db.execSQL("UPDATE threads SET"
                + " message_count=(SELECT COUNT(*)" + of + " AND type!=" + DRAFT + "),"
                + " date=(SELECT date" + newest + ","
                + " snippet=(SELECT body" + newest + ","
                + " read=NOT EXISTS (SELECT 1" + of + " AND read=0),"
                + " error=EXISTS (SELECT 1" + of + " AND type=" + FAILED + ")"
                + " WHERE _id=?1", id);
    }

    private static Set<Long> threadsOf(SQLiteDatabase db, String where, String[] args) {
        final Set<Long> out = new HashSet<>();
        try (Cursor c = db.query(true, "sms", new String[] {"thread_id"}, where, args,
                null, null, null, null)) {
            while (c.moveToNext()) {
                if (!c.isNull(0)) out.add(c.getLong(0));
            }
        }
        return out;
    }

    // ---- URIs ----

    private static String and(String a, String b) {
        if (a == null || a.isEmpty()) return b;
        if (b == null || b.isEmpty()) return a;
        return "(" + a + ") AND (" + b + ")";
    }

    private static int box(String name) {
        switch (name) {
            case "inbox": return INBOX;
            case "sent": return SENT;
            case "draft": return DRAFT;
            case "outbox": return OUTBOX;
            case "failed": return FAILED;
            case "queued": return QUEUED;
            default: return 0;
        }
    }

    private static long number(String s) {
        try {
            return Long.parseLong(s);
        } catch (NumberFormatException e) {
            return -1;
        }
    }

    // The messages content://sms/<path> names, as a condition on the sms table; null where
    // the path names none that this store has.
    private static String smsWhere(List<String> path) {
        if (path.isEmpty()) return "";
        final String first = path.get(0);
        final long id = number(first);
        if (path.size() == 1) {
            if (id >= 0) return "_id=" + id;
            if (box(first) != 0) return "type=" + box(first);
            if ("undelivered".equals(first)) {
                return "type IN (" + OUTBOX + "," + FAILED + "," + QUEUED + ")";
            }
            return null;
        }
        final long second = number(path.get(1));
        if (path.size() == 2 && second >= 0) {
            if (box(first) != 0) return "_id=" + second;
            if ("conversations".equals(first)) return "thread_id=" + second;
            if ("status".equals(first)) return "_id=" + second;
        }
        return null;
    }

    // A projection over the sms table for a caller that asks MmsSms' columns of it: a column
    // the table lacks is null, as an MMS column is in AOSP's union for an SMS row.
    private static String[] overSms(String[] projection) {
        if (projection == null) {
            final List<String> all = new ArrayList<>(SMS_COLUMNS);
            all.add("'sms' AS transport_type");
            return all.toArray(new String[0]);
        }
        final String[] out = new String[projection.length];
        for (int i = 0; i < out.length; i++) {
            final String p = projection[i];
            if (SMS_COLUMNS.contains(p) || !NAME.matcher(p).matches()) out[i] = p;
            else if ("transport_type".equals(p)) out[i] = "'sms' AS transport_type";
            else if ("normalized_date".equals(p)) out[i] = "date AS normalized_date";
            else out[i] = "NULL AS " + p;
        }
        return out;
    }

    // A read the store has no answer for, logged once for each authority and first segment:
    // the later segments and the parameters can be a number.
    private static final Set<String> sUnanswered =
            java.util.concurrent.ConcurrentHashMap.newKeySet();

    private static Cursor unanswered(Uri uri, String[] projection) {
        final List<String> path = uri.getPathSegments();
        final String what = uri.getAuthority() + "/" + (path.isEmpty() ? "" : path.get(0));
        if (sUnanswered.size() < 64 && sUnanswered.add(what)) {
            android.util.Log.i("acl.telephony", "SMS store: content://" + what
                    + " is answered with no rows");
        }
        return none(projection);
    }

    private static Cursor none(String[] projection) {
        return new MatrixCursor(projection != null ? projection : new String[] {"_id"}, 0);
    }

    private Cursor watched(Cursor c, Uri uri) {
        if (c != null) c.setNotificationUri(getContext().getContentResolver(), uri);
        return c;
    }

    private void changed(Uri uri) {
        final android.content.ContentResolver r = getContext().getContentResolver();
        r.notifyChange(uri, null);
        r.notifyChange(Uri.parse("content://sms/"), null);
        r.notifyChange(Uri.parse("content://mms-sms/"), null);
        r.notifyChange(Uri.parse("content://mms-sms/conversations/"), null);
    }

    @Override
    public Cursor query(Uri uri, String[] projection, String selection, String[] args,
            String sort) {
        final String authority = uri.getAuthority();
        if (MMS.equals(authority)) {
            if (!mayRead()) throw new SecurityException("Permission Denial: READ_SMS");
            return unanswered(uri, projection);
        }
        final SQLiteDatabase db = readable();
        if (db == null) return none(projection);
        final List<String> path = uri.getPathSegments();
        if (SMS.equals(authority)) {
            if (path.size() == 1 && "conversations".equals(path.get(0))) {
                return watched(db.rawQuery("SELECT thread_id, COUNT(*) AS msg_count,"
                        + " body AS snippet FROM (SELECT * FROM sms ORDER BY date) "
                        + (selection == null || selection.isEmpty() ? "" : "WHERE " + selection)
                        + " GROUP BY thread_id"
                        + (sort == null || sort.isEmpty() ? "" : " ORDER BY " + sort), args), uri);
            }
            final String where = smsWhere(path);
            if (where == null) return unanswered(uri, projection);
            return watched(db.query("sms", projection, and(where, selection), args, null, null,
                    sort == null || sort.isEmpty() ? "date DESC" : sort), uri);
        }
        return watched(threads(db, uri, path, projection, selection, args, sort), uri);
    }

    // content://mms-sms.
    private Cursor threads(SQLiteDatabase db, Uri uri, List<String> path, String[] projection,
            String selection, String[] args, String sort) {
        final String first = path.isEmpty() ? "" : path.get(0);
        final String order = sort == null || sort.isEmpty() ? null : sort;
        switch (first) {
            case "threadID": {
                final List<String> recipients = uri.getQueryParameters("recipient");
                if (recipients.isEmpty()) return none(new String[] {"_id"});
                long id;
                db.beginTransaction();
                try {
                    id = threadFor(db, recipients);
                    db.setTransactionSuccessful();
                } finally {
                    db.endTransaction();
                }
                final MatrixCursor c = new MatrixCursor(new String[] {"_id"}, 1);
                c.addRow(new Object[] {id});
                return c;
            }
            case "conversations": {
                if (path.size() == 1) {
                    if ("true".equals(uri.getQueryParameter("simple"))) {
                        return db.query("threads", projection, selection, args, null, null,
                                order == null ? "date DESC" : order);
                    }
                    // The newest message of each thread.
                    return db.query("sms", overSms(projection), and("_id IN (SELECT _id FROM sms s"
                            + " WHERE s.thread_id=sms.thread_id ORDER BY date DESC, _id DESC"
                            + " LIMIT 1)", selection), args, null, null,
                            order == null ? "date DESC" : order);
                }
                final long thread = number(path.get(1));
                if (thread < 0) return none(projection);
                if (path.size() == 2) {
                    return db.query("sms", overSms(projection), and("thread_id=" + thread,
                            selection), args, null, null, order == null ? "date ASC" : order);
                }
                if ("recipients".equals(path.get(2))) {
                    return db.query("threads", new String[] {"recipient_ids"}, "_id=" + thread,
                            null, null, null, null);
                }
                return none(projection);
            }
            case "complete-conversations":
                return db.query("sms", overSms(projection), selection, args, null, null,
                        order == null ? "date ASC" : order);
            case "canonical-address": {
                final long id = path.size() == 2 ? number(path.get(1)) : -1;
                return db.query("canonical_addresses", new String[] {"address"}, "_id=" + id,
                        null, null, null, null);
            }
            case "canonical-addresses":
                return db.query("canonical_addresses", projection, selection, args, null, null,
                        order);
            case "undelivered":
                return db.query("sms", overSms(projection), and("type IN (" + OUTBOX + ","
                        + FAILED + "," + QUEUED + ")", selection), args, null, null, order);
            case "draft":
                return db.query("sms", overSms(projection), and("type=" + DRAFT, selection),
                        args, null, null, order);
            case "locked": {
                final long thread = path.size() == 2 ? number(path.get(1)) : -1;
                return db.query("sms", new String[] {"_id"}, and("locked=1",
                        thread >= 0 ? "thread_id=" + thread : null), null, null, null, null, "1");
            }
            default:
                return unanswered(uri, projection);
        }
    }

    @Override
    public String getType(Uri uri) {
        if (!SMS.equals(uri.getAuthority())) return null;
        final List<String> path = uri.getPathSegments();
        if (!path.isEmpty() && number(path.get(path.size() - 1)) >= 0
                && !"conversations".equals(path.get(0))) {
            return "vnd.android.cursor.item/sms";
        }
        return path.size() == 1 && "conversations".equals(path.get(0))
                ? "vnd.android.cursor.dir/sms-conversations" : "vnd.android.cursor.dir/sms";
    }

    private static ContentValues known(ContentValues in, List<String> columns) {
        final ContentValues out = new ContentValues();
        if (in == null) return out;
        for (String k : in.keySet()) {
            if (!columns.contains(k) || "_id".equals(k)) continue;
            final Object v = in.get(k);
            if (v == null) out.putNull(k);
            else if (v instanceof Long) out.put(k, (Long) v);
            else if (v instanceof Integer) out.put(k, (Integer) v);
            else if (v instanceof Boolean) out.put(k, (Boolean) v ? 1 : 0);
            else out.put(k, v.toString());
        }
        return out;
    }

    @Override
    public Uri insert(Uri uri, ContentValues values) {
        if (!SMS.equals(uri.getAuthority())) return null;
        // Android's answer to an app that is not the default SMS app.
        final Uri refused = uri.buildUpon().appendPath("0").build();
        if (!mayWrite()) return refused;
        final SQLiteDatabase db = db();
        final List<String> path = uri.getPathSegments();
        if (db == null || path.size() > 1) return refused;
        int type = path.isEmpty() ? 0 : box(path.get(0));
        if (!path.isEmpty() && type == 0) return refused;
        final ContentValues v = known(values, SMS_COLUMNS);
        if (type == 0) {
            final Integer given = v.getAsInteger("type");
            type = given != null && given != 0 ? given : INBOX;
        }
        v.put("type", type);
        if (!v.containsKey("date")) v.put("date", System.currentTimeMillis());
        if (!v.containsKey("read")) v.put("read", type == INBOX ? 0 : 1);
        if (!v.containsKey("sub_id")) v.put("sub_id", HostTelephony.SUB_ID);
        v.put("creator", getContext().getPackageName());
        final long id;
        db.beginTransaction();
        try {
            Long thread = v.getAsLong("thread_id");
            final String address = v.getAsString("address");
            if ((thread == null || thread == 0) && address != null && !address.isEmpty()) {
                thread = threadFor(db, java.util.Collections.singletonList(address));
                v.put("thread_id", thread);
            }
            id = db.insert("sms", null, v);
            if (thread != null && thread != 0) updateThread(db, thread);
            db.setTransactionSuccessful();
        } finally {
            db.endTransaction();
        }
        if (id < 0) return null;
        final Uri made = Uri.parse("content://sms/" + id);
        changed(made);
        return made;
    }

    @Override
    public int update(Uri uri, ContentValues values, String selection, String[] args) {
        return write(uri, values, selection, args, false);
    }

    @Override
    public int delete(Uri uri, String selection, String[] args) {
        return write(uri, null, selection, args, true);
    }

    private int write(Uri uri, ContentValues values, String selection, String[] args,
            boolean delete) {
        final String authority = uri.getAuthority();
        if (MMS.equals(authority) || !mayWrite()) return 0;
        final SQLiteDatabase db = db();
        if (db == null) return 0;
        final List<String> path = uri.getPathSegments();
        String where;
        ContentValues threadValues = null;
        long thread = -1;
        if (SMS.equals(authority)) {
            where = smsWhere(path);
        } else if (path.size() == 2 && "conversations".equals(path.get(0))) {
            if ("obsolete".equals(path.get(1))) {
                return delete ? db.delete("threads", "_id NOT IN (SELECT DISTINCT thread_id"
                        + " FROM sms WHERE thread_id NOT NULL)", null) : 0;
            }
            thread = number(path.get(1));
            where = thread < 0 ? null : "thread_id=" + thread;
            if (!delete) threadValues = known(values, Arrays.asList("archived"));
        } else {
            where = null;
        }
        if (where == null) return 0;
        where = and(where, selection);
        final ContentValues v = delete ? null : known(values, SMS_COLUMNS);
        int n = 0;
        db.beginTransaction();
        try {
            final Set<Long> threads = threadsOf(db, where, args);
            if (delete) {
                n = db.delete("sms", where, args);
            } else if (v.size() > 0) {
                n = db.update("sms", v, where, args);
                threads.addAll(threadsOf(db, where, args));
            }
            for (long t : threads) updateThread(db, t);
            if (threadValues != null && threadValues.size() > 0) {
                final int m = db.update("threads", threadValues, "_id=" + thread, null);
                if (v.size() == 0) n = m;
            }
            db.setTransactionSuccessful();
        } finally {
            db.endTransaction();
        }
        if (n > 0) changed(uri);
        return n;
    }
}
