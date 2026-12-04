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
import android.provider.DocumentsContract;
import android.provider.OpenableColumns;

import java.io.ByteArrayOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;

/**
 * Asks for files the ways an app does: one to open (OPEN_DOCUMENT, read and kept), a place to
 * save one (CREATE_DOCUMENT, written), several (GET_CONTENT with EXTRA_ALLOW_MULTIPLE, in a
 * chooser), a folder (OPEN_DOCUMENT_TREE, listed, written to and tidied through
 * DocumentsContract), and one the user backs out of. The test's stand-in chooser answers each
 * in turn. Last, it asks the Files app to show the folder, as an app whose files are kept
 * behind a documents provider does, and waits for a file to be added there: the test taps
 * a4l's Files screen's "Add files", and the stand-in chooser picks the file.
 */
public final class Main extends Activity {
    private static void log(String s) { System.out.println("FILES: " + s); }

    private Uri mTree;  // the folder chosen in step 4
    private final android.os.Handler mMain = new android.os.Handler(android.os.Looper.getMainLooper());
    private long mWaitUntil;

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

    // The names in a folder, sorted, with "/" after a folder's.
    private String children(Uri tree, Uri folder) {
        final Uri list = DocumentsContract.buildChildDocumentsUriUsingTree(tree,
                DocumentsContract.getDocumentId(folder));
        final java.util.List<String> names = new java.util.ArrayList<>();
        try (Cursor c = getContentResolver().query(list, new String[] {
                DocumentsContract.Document.COLUMN_DISPLAY_NAME,
                DocumentsContract.Document.COLUMN_MIME_TYPE}, null, null, null)) {
            while (c != null && c.moveToNext()) {
                names.add(c.getString(0) + (DocumentsContract.Document.MIME_TYPE_DIR
                        .equals(c.getString(1)) ? "/" : ""));
            }
        }
        java.util.Collections.sort(names);
        return names.toString();
    }

    // Until the file added through the Files screen is in the folder.
    private void waitForAdded() {
        final Uri root = DocumentsContract.buildDocumentUriUsingTree(mTree,
                DocumentsContract.getTreeDocumentId(mTree));
        final String has = children(mTree, root);
        if (has.contains("a.txt")) {
            log("folder after adding has " + has);
            log("PASS");
            System.exit(0);
        }
        if (android.os.SystemClock.uptimeMillis() > mWaitUntil) {
            log("FAIL nothing was added; the folder has " + has);
            System.exit(1);
        }
        mMain.postDelayed(this::waitForAdded, 300);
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
                    startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE), 4);
                    break;
                }
                case 4: {
                    final Uri tree = data.getData();
                    mTree = tree;
                    cr.takePersistableUriPermission(tree, Intent.FLAG_GRANT_READ_URI_PERMISSION
                            | Intent.FLAG_GRANT_WRITE_URI_PERMISSION);
                    final Uri root = DocumentsContract.buildDocumentUriUsingTree(tree,
                            DocumentsContract.getTreeDocumentId(tree));
                    log("folder " + (result == RESULT_OK) + " has " + children(tree, root));
                    // A file made in it, written and read back; a folder made in it; a name
                    // taken twice; one renamed; one deleted.
                    final Uri made = DocumentsContract.createDocument(cr, root, "text/plain",
                            "made");
                    try (OutputStream out = cr.openOutputStream(made, "wt")) {
                        out.write("made in the folder\n".getBytes(StandardCharsets.UTF_8));
                    }
                    final Uri again = DocumentsContract.createDocument(cr, root, "text/plain",
                            "made.txt");
                    final Uri sub = DocumentsContract.createDocument(cr, root,
                            DocumentsContract.Document.MIME_TYPE_DIR, "sub");
                    final Uri renamed = DocumentsContract.renameDocument(cr, again, "kept.txt");
                    final boolean deleted = DocumentsContract.deleteDocument(cr,
                            DocumentsContract.buildDocumentUriUsingTree(tree,
                                    DocumentsContract.getTreeDocumentId(tree) + "/old.txt"));
                    log("folder made " + nameAndSize(made) + " reads '" + read(made)
                            + "' renamed " + nameAndSize(renamed) + " deleted " + deleted
                            + " sub " + children(tree, sub));
                    log("folder now has " + children(tree, root) + " persisted "
                            + cr.getPersistedUriPermissions().size());
                    // A document outside the folder is not reached through it.
                    boolean outside = false;
                    try {
                        cr.openInputStream(DocumentsContract.buildDocumentUriUsingTree(tree,
                                DocumentsContract.getTreeDocumentId(tree) + "/../outside.txt"))
                                .close();
                    } catch (Exception e) {
                        outside = true;
                    }
                    log("folder outside refused " + outside);
                    startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT)
                            .setType("image/*"), 5);
                    break;
                }
                case 5:
                    log("cancelled " + (result == RESULT_CANCELED) + " data " + (data != null));
                    // An address the app did not get is not served.
                    boolean refused = false;
                    try {
                        cr.openInputStream(Uri.parse("content://org.acl.files/99/x")).close();
                    } catch (Exception e) {
                        refused = true;
                    }
                    log("other refused " + refused);
                    final Intent files = new Intent(Intent.ACTION_VIEW, mTree).setClassName(
                            "com.android.documentsui",
                            "com.android.documentsui.files.FilesActivity");
                    log("files screen resolves "
                            + (getPackageManager().resolveActivity(files, 0) != null));
                    startActivity(files);
                    mWaitUntil = android.os.SystemClock.uptimeMillis() + 45000;
                    mMain.postDelayed(this::waitForAdded, 300);
                    break;
                default:
                    break;
            }
        } catch (Throwable t) {
            fail(t);
        }
    }
}
