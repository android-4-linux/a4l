// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design, from the public documentation of
// android.content.Context (createDeviceProtectedStorageContext, moveSharedPreferencesFrom,
// moveDatabaseFrom) and its ContextImpl (AOSP, Apache-2.0). No GPL-3.0 sources.
package org.acl.internal;

import android.content.Context;
import android.content.ContextWrapper;
import android.content.SharedPreferences;
import android.database.DatabaseErrorHandler;
import android.database.sqlite.SQLiteDatabase;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileNotFoundException;
import java.io.FileOutputStream;

/**
 * An app's context for one of its two storages: the same app, with the files, preferences and
 * databases of the directories given here.
 *
 * <p>On Android device-protected storage can be read before the user first unlocks the device,
 * and credential-protected storage, the ordinary one, only after. a4l encrypts neither. What an
 * app sees is that they are two places: Play services keeps its modules in the first and
 * deletes the copy an older version left in the second.
 *
 * <p>An app is given it through {@link RootContext}, so that code unwrapping a context stops
 * here, as at Android's ContextImpl, and does not go on to the other storage.
 */
final class StorageContext extends ContextWrapper {
    private final File data;
    private final File cache;
    private final boolean device;

    private StorageContext(Context base, File data, File cache, boolean device) {
        super(base);
        this.data = data;
        this.cache = cache;
        this.device = device;
    }

    static Context device(Context app, File data, File cache) {
        return new RootContext(new StorageContext(app, data, cache, true));
    }

    static Context credential(Context app, File data, File cache) {
        return new RootContext(new StorageContext(app, data, cache, false));
    }

    // A context made from this one has the same storage.
    private Context same(Context made) {
        return new RootContext(new StorageContext(made, data, cache, device));
    }

    @Override public boolean isDeviceProtectedStorage() { return device; }
    @Override public boolean isCredentialProtectedStorage() { return !device; }

    @Override public Context createAttributionContext(String tag) {
        return same(super.createAttributionContext(tag));
    }
    @Override public Context createContext(android.content.ContextParams params) {
        return same(super.createContext(params));
    }
    @Override public Context createContextAsUser(android.os.UserHandle user, int flags) {
        return same(super.createContextAsUser(user, flags));
    }
    @Override public Context createConfigurationContext(android.content.res.Configuration c) {
        return same(super.createConfigurationContext(c));
    }
    @Override public Context createDisplayContext(android.view.Display display) {
        return same(super.createDisplayContext(display));
    }

    // ContextWrapper does not hand this one on.
    @Override public int getAssociatedDisplayId() {
        return getBaseContext().getAssociatedDisplayId();
    }

    private static File ensure(File d) {
        d.mkdirs();
        return d;
    }

    @Override public File getDataDir() { return ensure(data); }
    @Override public File getFilesDir() { return ensure(new File(data, "files")); }
    @Override public File getNoBackupFilesDir() { return ensure(new File(data, "no_backup")); }
    @Override public File getCacheDir() { return ensure(cache); }
    @Override public File getCodeCacheDir() { return ensure(new File(cache, "code_cache")); }
    @Override public File getDir(String name, int mode) {
        return ensure(new File(data, "app_" + name));
    }

    @Override public File getFileStreamPath(String name) {
        return new File(getFilesDir(), name);
    }
    @Override public FileInputStream openFileInput(String name) throws FileNotFoundException {
        return new FileInputStream(getFileStreamPath(name));
    }
    @Override public FileOutputStream openFileOutput(String name, int mode)
            throws FileNotFoundException {
        return new FileOutputStream(getFileStreamPath(name), (mode & MODE_APPEND) != 0);
    }
    @Override public boolean deleteFile(String name) { return getFileStreamPath(name).delete(); }
    @Override public String[] fileList() {
        final String[] l = getFilesDir().list();
        return l != null ? l : new String[0];
    }

    @Override public File getSharedPreferencesPath(String name) {
        if (name != null && name.indexOf(File.separatorChar) >= 0)
            throw new IllegalArgumentException("File " + name + " contains a path separator");
        return new File(ensure(new File(data, "shared_prefs")), name + ".xml");
    }
    @Override public SharedPreferences getSharedPreferences(String name, int mode) {
        return getSharedPreferences(getSharedPreferencesPath(name), mode);
    }
    @Override public boolean deleteSharedPreferences(String name) {
        final File f = getSharedPreferencesPath(name);
        final File bak = new File(f.getPath() + ".bak");
        HostBootstrap.AppContext.forgetPreferences(f, f);
        f.delete();
        bak.delete();
        return !f.exists() && !bak.exists();
    }

    @Override public File getDatabasePath(String name) {
        if (name.startsWith("/")) return new File(name);
        return new File(ensure(new File(data, "databases")), name);
    }
    @Override public SQLiteDatabase openOrCreateDatabase(String name, int mode,
            SQLiteDatabase.CursorFactory factory) {
        return openOrCreateDatabase(name, mode, factory, null);
    }
    @Override public SQLiteDatabase openOrCreateDatabase(String name, int mode,
            SQLiteDatabase.CursorFactory factory, DatabaseErrorHandler handler) {
        return SQLiteDatabase.openOrCreateDatabase(getDatabasePath(name).getPath(), factory,
                handler);
    }
    @Override public boolean deleteDatabase(String name) {
        return SQLiteDatabase.deleteDatabase(getDatabasePath(name));
    }
    @Override public String[] databaseList() {
        final String[] l = new File(data, "databases").list();
        return l != null ? l : new String[0];
    }

    @Override public boolean moveSharedPreferencesFrom(Context from, String name) {
        return movePreferences(from, this, name);
    }
    @Override public boolean moveDatabaseFrom(Context from, String name) {
        return moveDatabase(from, this, name);
    }

    static boolean movePreferences(Context from, Context to, String name) {
        final File a = from.getSharedPreferencesPath(name);
        final File b = to.getSharedPreferencesPath(name);
        if (a.equals(b)) return true;
        final boolean ok = move(a, b, "", ".bak");
        HostBootstrap.AppContext.forgetPreferences(a, b);
        return ok;
    }

    static boolean moveDatabase(Context from, Context to, String name) {
        final File a = from.getDatabasePath(name);
        final File b = to.getDatabasePath(name);
        return a.equals(b) || move(a, b, "", "-journal", "-wal", "-shm");
    }

    // Renames what there is of `a` and the files that go with it. True when none is left
    // behind, which is also so when there was none.
    private static boolean move(File a, File b, String... suffixes) {
        boolean ok = true;
        for (String s : suffixes) {
            final File f = new File(a.getPath() + s);
            if (f.exists()) ok &= f.renameTo(new File(b.getPath() + s));
        }
        return ok;
    }
}
