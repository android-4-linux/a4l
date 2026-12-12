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
