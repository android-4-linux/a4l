// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code. The calls answered are those Google Play services, the Play
// Store and Google Maps were seen to make of the authority under a4l (their URIs, selection
// arguments and values); android.content.ContentProvider as the Android SDK documents it. No
// GPL-3.0 sources.
package org.acl.internal;

import android.content.ContentProvider;
import android.content.ContentValues;
import android.database.Cursor;
import android.database.MatrixCursor;
import android.net.Uri;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.util.Map;
import java.util.TreeMap;

/**
 * The provider {@code com.google.android.gsf.gservices}: the key-value store through which
 * Google's apps read the values Play services keeps for the device, the Android ID of its
 * check-in among them. On a phone it belongs to Google Services Framework, a system app a4l does
 * not have, so a4l has it in Play services' process, which is the one that writes it. Without
 * it every read is empty: the Play Store finds an Android ID of 0 and its requests are refused.
 *
 * <p>Reads: the keys, or under {@code /prefix} the prefixes, are the selection arguments; the
 * rows are (key, value). Writes: {@code /main} replaces the values and {@code /main_diff}
 * changes the ones named, a null value removing its key. Only Play services writes.
 *
 * <p>The values are kept in a file of the app's own, and an app reads them over a4l's broker
 * when its manifest asks for {@link #READ_PERMISSION}, as on Android.
 */
public final class GservicesProvider extends ContentProvider {
    static final String AUTHORITY = "com.google.android.gsf.gservices";
    static final String OWNER = "com.google.android.gms";
    static final String READ_PERMISSION =
            "com.google.android.providers.gsf.permission.READ_GSERVICES";

    private static final String FILE = "a4l-gservices";
    private static final int MAGIC = 0x41344753;  // "A4GS"
    // Bounds on what is kept and read back: Play services writes about 1400 values, 90 KB.
    private static final int MAX_ENTRIES = 1 << 16;
    private static final int MAX_STRING = 1 << 20;
    private static final String[] COLUMNS = {"key", "value"};

    private final Object mLock = new Object();
    private TreeMap<String, String> mValues;  // null until first used; guarded by mLock

    @Override
    public boolean onCreate() {
        return true;
    }

    private File file() {
        return new File(getContext().getFilesDir(), FILE);
    }

    // The values, read from the file at first use. Call with mLock held.
    private TreeMap<String, String> values() {
        if (mValues != null) return mValues;
        final TreeMap<String, String> m = new TreeMap<>();
        final File f = file();
        if (f.isFile()) {
            try (DataInputStream in = new DataInputStream(
                    new java.io.BufferedInputStream(new FileInputStream(f)))) {
                if (in.readInt() != MAGIC) throw new IOException("not a values file");
                final int n = in.readInt();
                if (n < 0 || n > MAX_ENTRIES) throw new IOException("count " + n);
                for (int i = 0; i < n; i++) {
                    final String k = readString(in);
                    m.put(k, readString(in));
                }
            } catch (IOException | RuntimeException e) {
                // Play services writes them again at its next start.
                android.util.Log.w("acl", "gservices: " + f.getName() + " not read: " + e);
                m.clear();
            }
        }
        mValues = m;
        return m;
    }

    private static String readString(DataInputStream in) throws IOException {
        final int n = in.readInt();
        if (n < 0 || n > MAX_STRING) throw new IOException("length " + n);
        final byte[] b = new byte[n];
        in.readFully(b);
        return new String(b, StandardCharsets.UTF_8);
    }

    private static void writeString(DataOutputStream out, String s) throws IOException {
        final byte[] b = s.getBytes(StandardCharsets.UTF_8);
        out.writeInt(b.length);
        out.write(b);
    }

    // Writes the values beside the file and moves them over it. Call with mLock held.
    private void save(TreeMap<String, String> m) {
        final File f = file();
        final File tmp = new File(f.getPath() + ".new");
        try {
            f.getParentFile().mkdirs();
            try (FileOutputStream fos = new FileOutputStream(tmp);
                    DataOutputStream out = new DataOutputStream(
                            new java.io.BufferedOutputStream(fos))) {
                // The Android ID is among them: for the app's user alone.
                android.system.Os.fchmod(fos.getFD(), 0600);
                out.writeInt(MAGIC);
                out.writeInt(m.size());
                for (Map.Entry<String, String> e : m.entrySet()) {
                    writeString(out, e.getKey());
                    writeString(out, e.getValue());
                }
                out.flush();
                fos.getFD().sync();
            }
            if (!tmp.renameTo(f)) throw new IOException("rename failed");
        } catch (IOException | android.system.ErrnoException | RuntimeException e) {
            tmp.delete();
            android.util.Log.w("acl", "gservices: values not saved: " + e);
        }
    }

    @Override
    public Cursor query(Uri uri, String[] projection, String selection, String[] args,
            String sortOrder) {
        final MatrixCursor c = new MatrixCursor(COLUMNS);
        if (args == null) return c;
        final boolean prefix = "prefix".equals(uri.getLastPathSegment());
        synchronized (mLock) {
            final TreeMap<String, String> m = values();
            if (prefix) {
                final java.util.TreeSet<String> seen = new java.util.TreeSet<>();
                for (String p : args) {
                    if (p == null) continue;
                    for (Map.Entry<String, String> e : m.tailMap(p, true).entrySet()) {
                        if (!e.getKey().startsWith(p)) break;
                        if (seen.add(e.getKey())) c.addRow(new Object[] {e.getKey(), e.getValue()});
                    }
                }
            } else {
                for (String k : args) {
                    final String v = k == null ? null : m.get(k);
                    if (v != null) c.addRow(new Object[] {k, v});
                }
            }
        }
        return c;
    }

    @Override
    public int update(Uri uri, ContentValues values, String selection, String[] args) {
        if (android.os.Binder.getCallingUid() != android.os.Process.myUid())
            throw new SecurityException("only " + OWNER + " writes " + AUTHORITY);
        final String what = uri.getLastPathSegment();
        final boolean replace = "main".equals(what);
        if (values == null || (!replace && !"main_diff".equals(what))) return 0;
        int changed = 0;
        synchronized (mLock) {
            final TreeMap<String, String> m = values();
            final TreeMap<String, String> next = replace ? new TreeMap<>() : new TreeMap<>(m);
            for (String k : values.keySet()) {
                final Object o = values.get(k);
                final String v = o == null ? null : o.toString();
                if (v == null) next.remove(k);
                else if (k.length() <= MAX_STRING && v.length() <= MAX_STRING) next.put(k, v);
            }
            if (next.size() > MAX_ENTRIES) return 0;
            if (next.equals(m)) return 0;
            changed = values.size();
            mValues = next;
            save(next);
        }
        getContext().getContentResolver().notifyChange(
                new Uri.Builder().scheme("content").authority(AUTHORITY).build(), null);
        return changed;
    }

    @Override
    public String getType(Uri uri) {
        return null;
    }

    @Override
    public Uri insert(Uri uri, ContentValues values) {
        return null;
    }

    @Override
    public int delete(Uri uri, String selection, String[] args) {
        return 0;
    }
}
