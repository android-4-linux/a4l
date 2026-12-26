// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; Android SDK docs (Context.getSharedPreferences,
// getDataDir, deleteSharedPreferences, PackageManager.GET_RESOLVED_FILTER). No
// GPL-3.0 sources.
//
// SharedPreferences as an app sees them, and the browser a4l reports. Each check logs
// "PREFS: <name> ok" or "PREFS: <name> FAIL <why>", then "PREFS: done".
//   moved      a store a4l kept in $java.io.tmpdir/acl-prefs-<pkg> (the harness puts one
//              there) is read from shared_prefs, and the old file is gone
//   shared     the Activity and the Application get one store for one name
//   written    a commit reaches <data dir>/shared_prefs/<name>.xml
//   deleted    deleteSharedPreferences removes the file and the store starts empty
//   separator  a name with a '/' is refused
//   browser    a web link resolves with the filter of a full browser (AppAuth's check)
//   browserpkg the package of that browser is found, with a signature (AppAuth drops a
//              browser whose package lookup fails)
//   appcontext the Application's context answers what a ContextWrapper hands to its base:
//              createAttributionContext and createContext (Play services' Application calls
//              the first in attachBaseContext), isUiContext, getParams, the bulk URI
//              permission checks and startActivities
//   classifier the text classification service is there, by class and by name, one per
//              context. Its classifier does nothing until the app sets one, and a session
//              made from it answers.
//   storage    device-protected storage. "PREFS: storages <1|2>, kept <value>" says whether it
//              is a place of its own and what its store "kept" holds. With two: files,
//              preferences and databases are apart, the two move...From calls move, and
//              contexts made from one keep its storage. With one: it is the app's context
package com.acl.prefs;

import android.app.Activity;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.SharedPreferences;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.pm.ResolveInfo;
import android.net.Uri;
import android.os.Bundle;
import android.util.Log;
import android.view.textclassifier.TextClassification;
import android.view.textclassifier.TextClassificationContext;
import android.view.textclassifier.TextClassificationManager;
import android.view.textclassifier.TextClassifier;
import java.io.File;
import java.util.List;

public class Main extends Activity {
    private static void report(String name, String failure) {
        Log.i("acl", "PREFS: " + name + (failure == null ? " ok" : " FAIL " + failure));
    }

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        final String tmp = System.getProperty("java.io.tmpdir", "/tmp");
        Log.i("acl", "PREFS: tmpdir " + tmp);
        try {
            check(tmp);
        } catch (Throwable t) {
            report("all", String.valueOf(t));
        }
        Log.i("acl", "PREFS: done");
        finish();
    }

    private void check(String tmp) {
        final File old = new File(tmp, "acl-prefs-" + getPackageName() + "/moved.xml");
        final String movedValue = getSharedPreferences("moved", MODE_PRIVATE).getString("k", null);
        report("moved", !"from-tmp".equals(movedValue) ? "read " + movedValue
                        : old.exists() ? old + " still there" : null);

        final File f = new File(getDataDir(), "shared_prefs/acl.xml");
        final SharedPreferences mine = getSharedPreferences("acl", MODE_PRIVATE);
        final Context app = getApplicationContext();
        final SharedPreferences apps = app.getSharedPreferences("acl", MODE_PRIVATE);
        mine.edit().putString("k", "v").commit();
        report("shared", mine == apps && "v".equals(apps.getString("k", null)) ? null
                         : "two stores (app's reads " + apps.getString("k", null) + ")");
        report("written", f.isFile() ? null : f + " missing");

        final boolean gone = app.deleteSharedPreferences("acl");
        final String after = getSharedPreferences("acl", MODE_PRIVATE).getString("k", null);
        report("deleted", gone && !f.exists() && after == null ? null
                          : "returned " + gone + ", file " + f.exists() + ", value " + after);

        String sep;
        try {
            getSharedPreferences("a/b", MODE_PRIVATE);
            sep = "accepted";
        } catch (IllegalArgumentException e) {
            sep = null;
        }
        report("separator", sep);

        final Intent web = new Intent(Intent.ACTION_VIEW, Uri.parse("http://www.example.com"))
                .addCategory(Intent.CATEGORY_BROWSABLE);
        final List<ResolveInfo> l =
                getPackageManager().queryIntentActivities(web, PackageManager.GET_RESOLVED_FILTER);
        final IntentFilter fl = l.isEmpty() ? null : l.get(0).filter;
        report("browser", fl != null && fl.hasAction(Intent.ACTION_VIEW)
                          && fl.hasCategory(Intent.CATEGORY_BROWSABLE)
                          && fl.hasDataScheme("http") && fl.hasDataScheme("https")
                          ? null : l.isEmpty() ? "no answer" : "filter " + fl);
        String pkgFailure = l.isEmpty() ? "no answer" : null;
        if (pkgFailure == null) {
            try {
                final PackageInfo pi = getPackageManager().getPackageInfo(
                        l.get(0).activityInfo.packageName, PackageManager.GET_SIGNATURES);
                if (pi.signatures == null || pi.signatures.length == 0) {
                    pkgFailure = "no signatures";
                }
            } catch (PackageManager.NameNotFoundException e) {
                pkgFailure = "not found: " + e.getMessage();
            }
        }
        report("browserpkg", pkgFailure);
        report("appcontext", appContextFailure(getApplicationContext()));
        report("classifier", classifierFailure());
        String failure;
        try {
            failure = storageFailure();
        } catch (ReflectiveOperationException e) {
            failure = String.valueOf(e);
        }
        report("storage", failure);
    }

    private String classifierFailure() {
        final TextClassificationManager m = getSystemService(TextClassificationManager.class);
        if (m == null) return "no service";
        if (m != getSystemService(TEXT_CLASSIFICATION_SERVICE)) return "another one by name";
        final Context app = getApplicationContext();
        if (app.getSystemService(TextClassificationManager.class) == null)
            return "no service in the Application";
        if (m.getTextClassifier() != TextClassifier.NO_OP)
            return "the default is " + m.getTextClassifier();
        final TextClassifier s = m.createTextClassificationSession(
                new TextClassificationContext.Builder(getPackageName(),
                        TextClassifier.WIDGET_TYPE_TEXTVIEW).build());
        final TextClassification[] got = new TextClassification[1];
        final Thread t = new Thread(() -> got[0] = s.classifyText(
                new TextClassification.Request.Builder("call 555 0100", 5, 13).build()));
        t.start();
        try {
            t.join(5000);
        } catch (InterruptedException e) {
            return String.valueOf(e);
        }
        s.destroy();
        if (got[0] == null) return "the session did not answer";
        final TextClassifier own = new TextClassifier() {};
        m.setTextClassifier(own);
        if (getSystemService(TextClassificationManager.class).getTextClassifier() != own)
            return "the app's own classifier was not kept";
        m.setTextClassifier(null);
        return m.getTextClassifier() == TextClassifier.NO_OP ? null
                : "after the app's own, " + m.getTextClassifier();
    }

    // Hidden, and used by Play services.
    private static Object hidden(Context c, String method) throws ReflectiveOperationException {
        return Context.class.getMethod(method).invoke(c);
    }

    private String storageFailure() throws ReflectiveOperationException {
        final Context de = createDeviceProtectedStorageContext();
        final boolean two = de.isDeviceProtectedStorage();
        Log.i("acl", "PREFS: storages " + (two ? 2 : 1) + ", kept "
                + de.getSharedPreferences("kept", MODE_PRIVATE).getString("k", null));
        getSharedPreferences("kept", MODE_PRIVATE).edit().putString("k", "yes").commit();
        final Context ce = (Context) hidden(de, "createCredentialProtectedStorageContext");
        if (isDeviceProtectedStorage()) return "the app's own context is device protected";
        if (!ce.getDataDir().equals(getDataDir())) return "credential storage " + ce.getDataDir();
        if (!two) {
            return de.getDataDir().equals(getDataDir()) ? null : "one, at " + de.getDataDir();
        }
        if (!Boolean.TRUE.equals(hidden(ce, "isCredentialProtectedStorage")))
            return "not credential protected";
        if (de.getDataDir().equals(getDataDir())) return "two in one directory";
        if (de.getFilesDir().equals(getFilesDir()) || de.getCacheDir().equals(getCacheDir())
                || de.getDir("d", 0).equals(getDir("d", 0))) return "a directory is shared";
        Context end = de;
        while (end instanceof android.content.ContextWrapper)
            end = ((android.content.ContextWrapper) end).getBaseContext();
        if (!end.isDeviceProtectedStorage()) return "unwrapped, it is the other storage";
        if (!de.createAttributionContext("t").isDeviceProtectedStorage())
            return "a context made from it has the other storage";
        if (!de.createDeviceProtectedStorageContext().getDataDir().equals(de.getDataDir()))
            return "asked twice, another directory";

        getSharedPreferences("mv", MODE_PRIVATE).edit().putString("k", "ce").commit();
        if (de.getSharedPreferences("mv", MODE_PRIVATE).contains("k")) return "a store is shared";
        if (!de.moveSharedPreferencesFrom(this, "mv")) return "moveSharedPreferencesFrom";
        if (!"ce".equals(de.getSharedPreferences("mv", MODE_PRIVATE).getString("k", null)))
            return "the moved store reads "
                    + de.getSharedPreferences("mv", MODE_PRIVATE).getAll();
        if (getSharedPreferences("mv", MODE_PRIVATE).contains("k")) return "the store is left";
        if (!de.moveSharedPreferencesFrom(this, "never")) return "moving no store";

        android.database.sqlite.SQLiteDatabase d = openOrCreateDatabase("mv.db",
                MODE_ENABLE_WRITE_AHEAD_LOGGING, null);
        d.execSQL("create table if not exists t(x)");
        d.execSQL("insert into t values(7)");
        d.close();
        if (!de.moveDatabaseFrom(this, "mv.db")) return "moveDatabaseFrom";
        if (getDatabasePath("mv.db").exists()) return "the database is left";
        d = de.openOrCreateDatabase("mv.db", 0, null);
        final long rows = android.database.DatabaseUtils.longForQuery(d,
                "select count(*) from t where x=7", null);
        d.close();
        if (rows < 1) return "the moved database has " + rows + " rows";
        if (!java.util.Arrays.asList(de.databaseList()).contains("mv.db")) return "databaseList";
        if (!de.deleteDatabase("mv.db") || de.getDatabasePath("mv.db").exists())
            return "deleteDatabase";

        // A database named by a full path in a directory that is not there yet: Android makes
        // that directory (ContextImpl.getDatabasePath), and an app counts on it.
        final java.io.File apart = new java.io.File(getCacheDir(), "apartdb");
        final String full = new java.io.File(apart, "a.db").getPath();
        if (apart.exists()) return "the directory of the test is there already";
        try {
            d = openOrCreateDatabase(full, 0, null);
            d.execSQL("create table if not exists t(x)");
            d.close();
        } catch (android.database.sqlite.SQLiteException e) {
            return "a database by full path in a new directory: " + e.getMessage();
        }
        if (!apart.isDirectory()) return "the directory of a full-path database was not made";
        if (!deleteDatabase(full) || !apart.delete()) return "deleting the full-path database";

        // The volume an app directory is on, and the room there: the default volume, as for
        // /data on Android.
        final android.os.storage.StorageManager sm =
                getSystemService(android.os.storage.StorageManager.class);
        try {
            final java.util.UUID uuid = sm.getUuidForPath(getCacheDir());
            if (!android.os.storage.StorageManager.UUID_DEFAULT.equals(uuid))
                return "the cache directory is on volume " + uuid;
            if (!android.os.storage.StorageManager.UUID_DEFAULT.equals(
                    sm.getUuidForPath(getFilesDir()))) return "the files directory's volume";
            if (sm.getAllocatableBytes(uuid) <= 0) return "no room on the default volume";
        } catch (java.io.IOException | RuntimeException e) {
            return "the volume of an app directory: " + e;
        }
        // A list a4l has no answer for comes back empty, as a service with nothing to list
        // answers: the recent tasks, which the Play Store reads when it follows a link.
        try {
            final android.app.ActivityManager am =
                    (android.app.ActivityManager) getSystemService(Context.ACTIVITY_SERVICE);
            if (am.getRecentTasks(1, 0) == null) return "no list of recent tasks";
        } catch (RuntimeException e) {
            return "the recent tasks: " + e;
        }
        return null;
    }

    private static String appContextFailure(Context app) {
        try {
            final Context tagged = app.createAttributionContext("probe");
            if (tagged == null) return "createAttributionContext returned null";
            if (!"probe".equals(tagged.getAttributionTag()))
                return "attribution tag " + tagged.getAttributionTag();
            if (tagged.getPackageName() == null) return "tagged context has no package";
            final Context made = app.createContext(
                    new android.content.ContextParams.Builder().setAttributionTag("p2").build());
            if (made == null) return "createContext returned null";
            if (app.isUiContext()) return "the Application's context is a UI context";
            app.getParams();  // null on Android for an Application's context
            final Uri uri = Uri.parse("content://com.acl.prefs.none/x");
            final int[] granted = app.checkCallingOrSelfUriPermissions(
                    java.util.Collections.singletonList(uri), Intent.FLAG_GRANT_READ_URI_PERMISSION);
            if (granted == null || granted.length != 1) return "checkCallingOrSelfUriPermissions";
            app.enforceCallingOrSelfUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION, "probe");
            app.startActivities(new Intent[0]);
            return null;
        } catch (RuntimeException e) {
            return String.valueOf(e);
        }
    }
}
