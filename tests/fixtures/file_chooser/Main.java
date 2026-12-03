// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; AOSP android.jar API stubs (Apache-2.0).
// No GPL-3.0 sources.
package com.acl.files;

import android.app.Activity;
import android.content.ContentResolver;
import android.content.Intent;
import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;
import android.provider.OpenableColumns;

import java.io.ByteArrayOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;

/**
 * Asks for files the four ways an app does: one to open (OPEN_DOCUMENT, read and kept), a place
 * to save one (CREATE_DOCUMENT, written), several (GET_CONTENT with EXTRA_ALLOW_MULTIPLE, in a
 * chooser), and one the user backs out of. The test's stand-in portal answers each in turn.
 */
public final class Main extends Activity {
    private static void log(String s) { System.out.println("FILES: " + s); }

    private void fail(Throwable t) {
        log("FAIL " + t);
        System.exit(1);
    }

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        final Intent open = new Intent(Intent.ACTION_OPEN_DOCUMENT)
                .addCategory(Intent.CATEGORY_OPENABLE).setType("text/plain");
        log("resolves " + (open.resolveActivity(getPackageManager()) != null));
        startActivityForResult(open, 1);
    }

    private String nameAndSize(Uri uri) {
        try (Cursor c = getContentResolver().query(uri, null, null, null, null)) {
            if (c == null || !c.moveToFirst()) return "none";
            return c.getString(c.getColumnIndexOrThrow(OpenableColumns.DISPLAY_NAME)) + " "
                    + c.getLong(c.getColumnIndexOrThrow(OpenableColumns.SIZE));
        }
    }

    private String read(Uri uri) throws Exception {
        try (InputStream in = getContentResolver().openInputStream(uri)) {
            final ByteArrayOutputStream out = new ByteArrayOutputStream();
            final byte[] buf = new byte[256];
            for (int n; (n = in.read(buf)) > 0; ) out.write(buf, 0, n);
            return out.toString("UTF-8").trim();
        }
    }

    @Override protected void onActivityResult(int code, int result, Intent data) {
        try {
            final ContentResolver cr = getContentResolver();
            switch (code) {
                case 1: {
                    final Uri uri = data.getData();
                    cr.takePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION);
                    log("open " + (result == RESULT_OK) + " " + nameAndSize(uri) + " type "
                            + cr.getType(uri) + " says '" + read(uri) + "' persisted "
                            + cr.getPersistedUriPermissions().size());
                    startActivityForResult(new Intent(Intent.ACTION_CREATE_DOCUMENT)
                            .addCategory(Intent.CATEGORY_OPENABLE).setType("text/plain")
                            .putExtra(Intent.EXTRA_TITLE, "notes.txt"), 2);
                    break;
                }
                case 2: {
                    final Uri uri = data.getData();
                    try (OutputStream out = cr.openOutputStream(uri, "wt")) {
                        out.write("written by the app\n".getBytes(StandardCharsets.UTF_8));
                    }
                    log("save " + (result == RESULT_OK) + " " + nameAndSize(uri));
                    final Intent several = new Intent(Intent.ACTION_GET_CONTENT)
                            .setType("*/*").putExtra(Intent.EXTRA_ALLOW_MULTIPLE, true);
                    startActivityForResult(Intent.createChooser(several, "Pick"), 3);
                    break;
                }
                case 3: {
                    final int n = data.getClipData() != null ? data.getClipData().getItemCount() : 0;
                    String says = "";
                    for (int i = 0; i < n; i++) {
                        says += (i > 0 ? "," : "") + read(data.getClipData().getItemAt(i).getUri());
                    }
                    log("several " + (result == RESULT_OK) + " " + n + " say " + says);
                    startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT)
                            .setType("image/*"), 4);
                    break;
                }
                case 4:
                    log("cancelled " + (result == RESULT_CANCELED) + " data " + (data != null));
                    // An address the app did not get is not served.
                    boolean refused = false;
                    try {
                        cr.openInputStream(Uri.parse("content://org.acl.files/99/x")).close();
                    } catch (Exception e) {
                        refused = true;
                    }
                    log("other refused " + refused);
                    log("PASS");
                    System.exit(0);
                    break;
                default:
                    break;
            }
        } catch (Throwable t) {
            fail(t);
        }
    }
}
