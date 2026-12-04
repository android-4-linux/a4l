// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; public Android API only. No GPL-3.0 sources.
//
// A content provider whose android:authorities is a string resource. The Activity asks the
// ContentResolver for the type of a URI under the authority the string holds, which reaches
// the provider only if it was installed under that name and not under the reference to it.
// It then lists the roots of a documents provider, which starts only if the manifest's
// android:permission reached it.
package com.acl.authres;

import android.app.Activity;
import android.content.ContentProvider;
import android.content.ContentValues;
import android.database.Cursor;
import android.net.Uri;
import android.database.MatrixCursor;
import android.os.Bundle;
import android.os.CancellationSignal;
import android.os.ParcelFileDescriptor;
import android.provider.DocumentsContract;
import android.provider.DocumentsProvider;
import android.util.Log;

public class Main extends Activity {
    public static class Files extends ContentProvider {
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
        @Override public boolean onCreate() { return true; }
        @Override public Cursor queryRoots(String[] projection) {
            final MatrixCursor c = new MatrixCursor(new String[] {
                    DocumentsContract.Root.COLUMN_ROOT_ID, DocumentsContract.Root.COLUMN_TITLE});
            c.addRow(new Object[] {"r", "fixture"});
            return c;
        }
        @Override public Cursor queryDocument(String id, String[] projection) { return null; }
        @Override public Cursor queryChildDocuments(String parent, String[] projection,
                String sort) {
            return null;
        }
        @Override public ParcelFileDescriptor openDocument(String id, String mode,
                CancellationSignal signal) {
            return null;
        }
    }

    @Override protected void onCreate(Bundle saved) {
        super.onCreate(saved);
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
        Log.i("acl", "AUTHORITY: " + authority + " type=" + type + " documents root=" + root);
        System.exit("text/x-fixture".equals(type) && "fixture".equals(root) ? 0 : 1);
    }
}
