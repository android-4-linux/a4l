// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; public Android API only. No GPL-3.0 sources.
//
// A content provider whose android:authorities is a string resource. The Activity asks the
// ContentResolver for the type of a URI under the authority the string holds, which reaches
// the provider only if it was installed under that name and not under the reference to it.
// While it is attached the provider finds itself by that authority and reads the XML its
// <meta-data> names, as a FileProvider does. Its context is the app's Application, as on Android.
// The manifest has it first, and the documents provider, which has an initOrder, starts before it.
// The Activity then lists the roots of a documents provider, which starts only if the
// manifest's android:permission reached it, and asks the Files app to open that provider, as an app
// whose files are kept behind one does from its launcher. a4l's own Files screen lists the
// root's folder, and the provider ends the run once it has been asked for it.
package com.acl.authres;

import android.app.Activity;
import android.content.ComponentName;
import android.content.ContentProvider;
import android.content.ContentValues;
import android.content.Context;
import android.content.pm.PackageManager;
import android.content.pm.ProviderInfo;
import android.content.res.XmlResourceParser;
import android.database.Cursor;
import android.net.Uri;
import android.database.MatrixCursor;
import android.os.Bundle;
import android.content.Intent;
import android.os.CancellationSignal;
import android.os.Handler;
import android.os.Looper;
import android.os.ParcelFileDescriptor;
import android.provider.DocumentsContract;
import android.provider.DocumentsProvider;
import android.util.Log;

public class Main extends Activity {
    public static class Files extends ContentProvider {
        static String paths = "not attached";

        // As a FileProvider does: it looks itself up by its authority, before it is
        // installed, and reads the paths file its <meta-data> names.
        @Override public void attachInfo(Context context, ProviderInfo info) {
            super.attachInfo(context, info);
            try {
                final PackageManager pm = context.getPackageManager();
                final ProviderInfo self = pm.resolveContentProvider(info.authority,
                        PackageManager.GET_META_DATA);
                if (self == null) {
                    paths = "not found";
                    return;
                }
                try (XmlResourceParser xml = self.loadXmlMetaData(pm, "com.acl.PATHS")) {
                    paths = xml == null ? "no xml" : "empty";
                    while (xml != null && xml.next() != XmlResourceParser.END_DOCUMENT) {
                        if (xml.getEventType() == XmlResourceParser.START_TAG
                                && "cache-path".equals(xml.getName())) {
                            paths = self.name.replaceFirst(".*\\$", "") + " exported="
                                    + self.exported + " " + xml.getAttributeValue(null, "name");
                        }
                    }
                }
                if (pm.resolveContentProvider("com.acl.authres.docs", 0) == null) {
                    paths += ", docs not found";
                }
                if (pm.resolveContentProvider("com.acl.authres.none", 0) != null) {
                    paths += ", an undeclared one found";
                }
                if (!Docs.started) paths += ", started before the one with an initOrder";
                if (!(getContext() instanceof android.app.Application)) {
                    paths += ", its context is a " + getContext().getClass().getName();
                }
            } catch (Exception e) {
                paths = e.toString();
            }
        }

        @Override public boolean onCreate() { return true; }
        @Override public String getType(Uri uri) { return "text/x-fixture"; }
        @Override public Cursor query(Uri u, String[] p, String s, String[] a, String o) {
            return null;
        }
        @Override public Uri insert(Uri u, ContentValues v) { return null; }
        @Override public int delete(Uri u, String s, String[] a) { return 0; }
        @Override public int update(Uri u, ContentValues v, String s, String[] a) { return 0; }
    }

    public static class Docs extends DocumentsProvider {
        static boolean started;

        @Override public boolean onCreate() {
            started = true;
            return true;
        }
        @Override public Cursor queryRoots(String[] projection) {
            final MatrixCursor c = new MatrixCursor(new String[] {
                    DocumentsContract.Root.COLUMN_ROOT_ID, DocumentsContract.Root.COLUMN_TITLE,
                    DocumentsContract.Root.COLUMN_DOCUMENT_ID});
            c.addRow(new Object[] {"r", "fixture", "top"});
            return c;
        }
        @Override public Cursor queryDocument(String id, String[] projection) { return null; }
        // The root's folder holds a file and a folder. Once it has been listed, the run ends.
        @Override public Cursor queryChildDocuments(String parent, String[] projection,
                String sort) {
            final MatrixCursor c = new MatrixCursor(new String[] {
                    DocumentsContract.Document.COLUMN_DOCUMENT_ID,
                    DocumentsContract.Document.COLUMN_DISPLAY_NAME,
                    DocumentsContract.Document.COLUMN_MIME_TYPE,
                    DocumentsContract.Document.COLUMN_SIZE});
            if ("top".equals(parent)) {
                c.addRow(new Object[] {"top/notes.txt", "notes.txt", "text/plain", 5L});
                c.addRow(new Object[] {"top/sub", "sub",
                        DocumentsContract.Document.MIME_TYPE_DIR, null});
                new Handler(Looper.getMainLooper()).postDelayed(() -> System.exit(0), 1500);
            }
            return c;
        }
        @Override public ParcelFileDescriptor openDocument(String id, String mode,
                CancellationSignal signal) {
            return null;
        }
    }

    // The app's own providers, as a library asks for them that looks for one it brought along.
    static String listed(PackageManager pm, String pkg) {
        try {
            final java.util.TreeSet<String> a = new java.util.TreeSet<>();
            final java.util.TreeSet<String> b = new java.util.TreeSet<>();
            for (ProviderInfo p : pm.getPackageInfo(pkg, PackageManager.GET_PROVIDERS).providers)
                a.add(p.authority + (p.applicationInfo != null && p.enabled ? "" : " (off)"));
            for (ProviderInfo p : pm.queryContentProviders(null, 0, 0)) b.add(p.authority);
            return a + " same=" + a.equals(b) + " unasked="
                    + (pm.getPackageInfo(pkg, 0).providers == null);
        } catch (Exception e) {
            return e.toString();
        }
    }

    // API 33's forms with typed flags answer as the older ones do.
    private static String typed(PackageManager pm, String pkg) {
        final PackageManager.ComponentInfoFlags f = PackageManager.ComponentInfoFlags.of(0);
        final StringBuilder sb = new StringBuilder();
        try {
            sb.append(pm.getActivityInfo(new ComponentName(pkg, pkg + ".Main"), f).exported);
            sb.append(' ').append(pm.getProviderInfo(
                    new ComponentName(pkg, pkg + ".Main$Docs"), f).authority);
            sb.append(' ').append(pm.resolveContentProvider(pkg + ".docs", f).authority);
            sb.append(' ').append(pm.getPackageUid(pkg, PackageManager.PackageInfoFlags.of(0))
                    == pm.getPackageUid(pkg, 0));
            pm.getServiceInfo(new ComponentName(pkg, pkg + ".None"), f);
        } catch (Exception e) {
            sb.append(' ').append(e.getClass().getSimpleName());
        }
        return sb.toString();
    }

    private static String activities(PackageManager pm, String pkg, int flags) {
        try {
            final java.util.TreeSet<String> names = new java.util.TreeSet<>();
            final android.content.pm.ActivityInfo[] all = pm.getPackageInfo(pkg, flags).activities;
            if (all == null) return "none";
            for (android.content.pm.ActivityInfo a : all)
                names.add(a.name.substring(pkg.length()) + (a.exported ? " exported" : ""));
            return names.toString();
        } catch (Exception e) {
            return e.toString();
        }
    }

    @Override protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        final PackageManager pm = getPackageManager();
        Log.i("acl", "TYPED: " + typed(pm, getPackageName()));
        Log.i("acl", "ACTIVITIES: " + activities(pm, getPackageName(), 0) + " "
                + activities(pm, getPackageName(), PackageManager.GET_ACTIVITIES) + " "
                + activities(pm, getPackageName(), PackageManager.GET_ACTIVITIES
                        | PackageManager.MATCH_DISABLED_COMPONENTS));
        Log.i("acl", "PROVIDERS: " + listed(getPackageManager(), getPackageName()));
        final String authority = getString(R.string.authority);
        final String type = getContentResolver().getType(
                Uri.parse("content://" + authority + "/x"));
        String root = null;
        try (Cursor c = getContentResolver().query(
                DocumentsContract.buildRootsUri("com.acl.authres.docs"), null, null, null,
                null)) {
            if (c != null && c.moveToFirst()) {
                root = c.getString(c.getColumnIndexOrThrow(DocumentsContract.Root.COLUMN_TITLE));
            }
        } catch (RuntimeException e) {
            root = e.toString();
        }
        final Intent files = new Intent(Intent.ACTION_VIEW,
                DocumentsContract.buildRootsUri("com.acl.authres.docs")).setClassName(
                "com.android.documentsui", "com.android.documentsui.files.FilesActivity");
        final boolean filesApp = getPackageManager().resolveActivity(files, 0) != null;
        Log.i("acl", "AUTHORITY: " + authority + " type=" + type + " documents root=" + root
                + " files app=" + filesApp + " title=" + getTitle());
        Log.i("acl", "PATHS: " + Files.paths);
        if (!"text/x-fixture".equals(type) || !"fixture".equals(root) || !filesApp
                || !"Fixture title".equals(String.valueOf(getTitle()))) {
            System.exit(1);
        }
        startActivity(files);
        // The provider ends the run when the Files screen lists its folder.
        new Handler(Looper.getMainLooper()).postDelayed(() -> System.exit(1), 20000);
    }
}
