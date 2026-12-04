// SPDX-License-Identifier: Apache-2.0
// Provenance: original; public Android API only (android.provider.DocumentsContract,
// android.widget). No GPL-3.0 sources.
package org.acl.internal;

import android.app.ActionBar;
import android.app.Activity;
import android.content.ContentProvider;
import android.content.ContentResolver;
import android.content.Intent;
import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.provider.DocumentsContract;
import android.provider.DocumentsContract.Document;
import android.provider.DocumentsContract.Root;
import android.provider.DocumentsProvider;
import android.text.format.Formatter;
import android.util.Log;
import android.provider.OpenableColumns;
import android.view.Menu;
import android.view.MenuItem;
import android.view.View;
import android.view.ViewGroup;
import android.widget.AdapterView;
import android.widget.BaseAdapter;
import android.widget.ListView;
import android.widget.TextView;
import android.widget.Toast;

import java.io.InputStream;
import java.io.OutputStream;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * The folders of a documents provider of the app's own: what the Files app shows on a phone
 * when an app asks it to open the app's storage.
 *
 * <p>An app that keeps its files behind a DocumentsProvider often has no screen of its own
 * for them. Its launcher starts the Files app on its provider's roots and finishes, and on
 * a4l, which has no Files app, it showed a toast and closed. {@link #wants} picks out that
 * request and {@link HostBootstrap} starts this Activity for it, in the app's window.
 *
 * <p>Folders open in place and Back goes up. A file is not opened: that would need a copy of
 * it outside the provider, and a provider that keeps its files encrypted gives them out in
 * the clear. Files are added the other way: in a folder the provider lets files be made in,
 * "Add files" asks the desktop's file chooser for them and copies each into a document the
 * provider makes, as the Files app's copy does. The provider is asked on a thread of this
 * Activity's own, and the log tells only how many entries a folder has and how many files
 * were added, never their names.
 */
public final class FilesActivity extends Activity {
    static final String CLASS = "org.acl.internal.FilesActivity";
    private static final String TAG = "acl";
    private static final int ADD = 1;  // the menu item, and the chooser's request code
    private static final String[] FILES_APPS = {
        "com.android.documentsui", "com.google.android.documentsui"};

    private static final class Entry {
        final String id, name;
        final boolean dir;
        final long size;
        Entry(String id, String name, boolean dir, long size) {
            this.id = id;
            this.name = name;
            this.dir = dir;
            this.size = size;
        }
    }

    // A folder on the way down: null id for the list of roots, when there are several.
    private static final class Level {
        final String id, name;
        Level(String id, String name) {
            this.id = id;
            this.name = name;
        }
    }

    private final Handler mMain = new Handler(Looper.getMainLooper());
    private final ExecutorService mWorker = Executors.newSingleThreadExecutor();
    private final List<Level> mPath = new ArrayList<>();
    private final List<Entry> mShown = new ArrayList<>();
    private String mAuthority;
    private Uri mAsked;
    private int mLoads;  // a load's answer is used only if no later load was started
    private boolean mGone;
    private boolean mCanAdd;  // the folder shown lets files be made in it
    private boolean mAdding;  // the chooser is up, or chosen files are being copied
    private TextView mEmpty;
    private BaseAdapter mAdapter;

    /**
     * Whether `intent` asks the Files app to open a documents provider of the app's own: an
     * ACTION_VIEW of a roots, root, document or tree address under the provider's authority,
     * naming the Files app or no app at all.
     */
    static boolean wants(Intent intent) {
        if (intent == null || !Intent.ACTION_VIEW.equals(intent.getAction())) return false;
        if (intent.getComponent() != null) {
            boolean files = false;
            for (String p : FILES_APPS) files |= p.equals(intent.getComponent().getPackageName());
            if (!files) return false;
        }
        return opens(intent.getData());
    }

    // Whether `u` is a roots, root, document or tree address of a documents provider of the
    // app's own.
    private static boolean opens(Uri u) {
        if (u == null || !"content".equals(u.getScheme()) || u.getAuthority() == null) {
            return false;
        }
        final List<String> seg = u.getPathSegments();
        if (seg.isEmpty() || !(seg.get(0).equals("root") || seg.get(0).equals("document")
                || seg.get(0).equals("tree"))) {
            return false;
        }
        final ContentProvider cp;
        synchronized (HostBootstrap.sProviderByAuthority) {
            cp = HostBootstrap.sProviderByAuthority.get(u.getAuthority());
        }
        return cp instanceof DocumentsProvider;
    }

    @Override protected void onCreate(Bundle saved) {
        setTheme(android.R.style.Theme_DeviceDefault_DayNight);
        super.onCreate(saved);
        mAsked = getIntent() != null ? getIntent().getData() : null;
        if (!opens(mAsked)) {
            finish();
            return;
        }
        mAuthority = mAsked.getAuthority();
        final ActionBar bar = getActionBar();
        if (bar != null) bar.setDisplayHomeAsUpEnabled(true);
        setTitle("Files");

        final android.widget.FrameLayout root = new android.widget.FrameLayout(this);
        final ListView list = new ListView(this);
        mAdapter = new Rows();
        list.setAdapter(mAdapter);
        list.setOnItemClickListener(new AdapterView.OnItemClickListener() {
            @Override public void onItemClick(AdapterView<?> parent, View v, int i, long id) {
                if (i < 0 || i >= mShown.size()) return;
                final Entry e = mShown.get(i);
                if (!e.dir) {
                    Toast.makeText(FilesActivity.this, "Files open only in the app",
                            Toast.LENGTH_SHORT).show();
                    return;
                }
                mPath.add(new Level(e.id, e.name));
                load();
            }
        });
        mEmpty = new TextView(this);
        mEmpty.setGravity(android.view.Gravity.CENTER);
        mEmpty.setTextAppearance(android.R.style.TextAppearance_Material_Body1);
        root.addView(list);
        root.addView(mEmpty);
        list.setEmptyView(mEmpty);
        setContentView(root);
        load();
    }

    // Ask the provider for the folder at the end of mPath, or for where to start when mPath
    // is empty, and show the answer if it is still wanted when it comes.
    private void load() {
        final int load = ++mLoads;
        final List<Level> path = new ArrayList<>(mPath);
        mEmpty.setText("");
        mWorker.execute(new Runnable() {
            @Override public void run() {
                List<Level> start = null;
                List<Entry> entries = null;
                String failed = null;
                boolean canAdd = false;
                try {
                    if (path.isEmpty()) {
                        start = start();
                        if (start.size() == 1) {
                            entries = children(start.get(0).id);
                        } else {
                            entries = new ArrayList<>();
                            for (Level l : start) entries.add(new Entry(l.id, l.name, true, -1));
                            start = Collections.singletonList(new Level(null, rootsTitle()));
                        }
                    } else {
                        entries = children(path.get(path.size() - 1).id);
                    }
                    final List<Level> at = start != null ? start : path;
                    final String here = at.get(at.size() - 1).id;
                    canAdd = here != null && takesFiles(here);
                } catch (RuntimeException e) {
                    failed = e.getClass().getSimpleName();
                }
                final List<Level> s = start;
                final List<Entry> got = entries;
                final String why = failed;
                final boolean add = canAdd;
                mMain.post(new Runnable() {
                    @Override public void run() {
                        if (mGone || load != mLoads) return;
                        if (s != null) {
                            mPath.clear();
                            mPath.addAll(s);
                        }
                        mCanAdd = add;
                        invalidateOptionsMenu();
                        show(got, why);
                    }
                });
            }
        });
    }

    private void show(List<Entry> entries, String failed) {
        mShown.clear();
        if (entries != null) mShown.addAll(entries);
        mAdapter.notifyDataSetChanged();
        mEmpty.setText(failed != null ? "This folder could not be read"
                : mPath.isEmpty() ? "Nothing to show" : "This folder is empty");
        final Level here = mPath.isEmpty() ? null : mPath.get(mPath.size() - 1);
        setTitle(here != null && here.name != null ? here.name : "Files");
        final ActionBar bar = getActionBar();
        if (bar != null) {
            final StringBuilder sub = new StringBuilder();
            for (int i = 0; i + 1 < mPath.size(); i++) {
                if (sub.length() > 0) sub.append(" / ");
                sub.append(mPath.get(i).name);
            }
            bar.setSubtitle(sub.length() > 0 ? sub : null);
        }
        Log.i(TAG, "files: " + mAuthority + ", depth " + mPath.size() + ": "
                + (failed != null ? "not read (" + failed + ")" : mShown.size() + " entries"));
    }

    // Where the address the app gave starts: its document, its tree's, its root's, or each
    // root the provider has.
    private List<Level> start() {
        final List<String> seg = mAsked.getPathSegments();
        final List<Level> out = new ArrayList<>();
        if (seg.get(0).equals("document") && seg.size() >= 2) {
            out.add(new Level(seg.get(1), nameOf(seg.get(1))));
            return out;
        }
        if (seg.get(0).equals("tree") && seg.size() >= 2) {
            final String id = seg.size() >= 4 && seg.get(2).equals("document")
                    ? seg.get(3) : seg.get(1);
            out.add(new Level(id, nameOf(id)));
            return out;
        }
        // "root" alone is every root; "root/<id>" is one of them.
        final String only = seg.size() >= 2 ? seg.get(1) : null;
        try (Cursor c = getContentResolver().query(DocumentsContract.buildRootsUri(mAuthority),
                null, null, null, null)) {
            while (c != null && c.moveToNext()) {
                final String rootId = string(c, Root.COLUMN_ROOT_ID);
                final String doc = string(c, Root.COLUMN_DOCUMENT_ID);
                if (doc == null || (only != null && !only.equals(rootId))) continue;
                final String title = string(c, Root.COLUMN_TITLE);
                out.add(new Level(doc, title != null ? title : rootId));
            }
        }
        return out;
    }

    private String rootsTitle() {
        final CharSequence app = getApplicationInfo().loadLabel(getPackageManager());
        return app != null ? app.toString() : "Files";
    }

    private String nameOf(String id) {
        try (Cursor c = getContentResolver().query(
                DocumentsContract.buildDocumentUri(mAuthority, id),
                new String[] {Document.COLUMN_DISPLAY_NAME}, null, null, null)) {
            if (c != null && c.moveToFirst()) return c.getString(0);
        }
        return null;
    }

    // A folder's entries, folders first, each group by name.
    private List<Entry> children(String id) {
        final List<Entry> out = new ArrayList<>();
        try (Cursor c = getContentResolver().query(
                DocumentsContract.buildChildDocumentsUri(mAuthority, id),
                new String[] {Document.COLUMN_DOCUMENT_ID, Document.COLUMN_DISPLAY_NAME,
                        Document.COLUMN_MIME_TYPE, Document.COLUMN_SIZE},
                null, null, null)) {
            while (c != null && c.moveToNext()) {
                final String doc = string(c, Document.COLUMN_DOCUMENT_ID);
                if (doc == null) continue;
                final String name = string(c, Document.COLUMN_DISPLAY_NAME);
                final int s = c.getColumnIndex(Document.COLUMN_SIZE);
                out.add(new Entry(doc, name != null ? name : doc,
                        Document.MIME_TYPE_DIR.equals(string(c, Document.COLUMN_MIME_TYPE)),
                        s >= 0 && !c.isNull(s) ? c.getLong(s) : -1));
            }
        }
        Collections.sort(out, (a, b) -> a.dir != b.dir ? (a.dir ? -1 : 1)
                : a.name.compareToIgnoreCase(b.name));
        return out;
    }

    // Whether the provider lets files be made in folder `id`.
    private boolean takesFiles(String id) {
        try (Cursor c = getContentResolver().query(
                DocumentsContract.buildDocumentUri(mAuthority, id),
                new String[] {Document.COLUMN_MIME_TYPE, Document.COLUMN_FLAGS},
                null, null, null)) {
            if (c == null || !c.moveToFirst()) return false;
            final int f = c.getColumnIndex(Document.COLUMN_FLAGS);
            return Document.MIME_TYPE_DIR.equals(string(c, Document.COLUMN_MIME_TYPE))
                    && f >= 0 && (c.getInt(f) & Document.FLAG_DIR_SUPPORTS_CREATE) != 0;
        }
    }

    @Override public boolean onCreateOptionsMenu(Menu menu) {
        menu.add(Menu.NONE, ADD, Menu.NONE, "Add files")
                .setShowAsAction(MenuItem.SHOW_AS_ACTION_ALWAYS | MenuItem.SHOW_AS_ACTION_WITH_TEXT);
        return true;
    }

    @Override public boolean onPrepareOptionsMenu(Menu menu) {
        final MenuItem add = menu.findItem(ADD);
        if (add != null) {
            add.setVisible(mCanAdd);
            add.setEnabled(mCanAdd && !mAdding);
        }
        return true;
    }

    // Ask the desktop's file chooser for files to add to the folder shown.
    private void chooseFilesToAdd() {
        if (mAdding || !mCanAdd || mPath.isEmpty()) return;
        mAdding = true;
        invalidateOptionsMenu();
        final Intent open = new Intent(Intent.ACTION_OPEN_DOCUMENT)
                .addCategory(Intent.CATEGORY_OPENABLE).setType("*/*")
                .putExtra(Intent.EXTRA_ALLOW_MULTIPLE, true);
        startActivityForResult(Intent.createChooser(open, "Add files"), ADD);
    }

    @Override protected void onActivityResult(int request, int result, Intent data) {
        if (request != ADD) return;
        final List<Uri> chosen = new ArrayList<>();
        if (result == RESULT_OK && data != null) {
            if (data.getClipData() != null) {
                for (int i = 0; i < data.getClipData().getItemCount(); i++) {
                    final Uri u = data.getClipData().getItemAt(i).getUri();
                    if (u != null) chosen.add(u);
                }
            } else if (data.getData() != null) {
                chosen.add(data.getData());
            }
        }
        if (chosen.isEmpty() || mPath.isEmpty() || mPath.get(mPath.size() - 1).id == null) {
            mAdding = false;
            invalidateOptionsMenu();
            return;
        }
        final String folder = mPath.get(mPath.size() - 1).id;
        mWorker.execute(new Runnable() {
            @Override public void run() {
                int added = 0;
                for (Uri u : chosen) {
                    if (Thread.currentThread().isInterrupted()) break;
                    if (copyIn(u, folder)) added++;
                }
                final int n = added;
                Log.i(TAG, "files: " + mAuthority + ", added " + n + " of " + chosen.size());
                mMain.post(new Runnable() {
                    @Override public void run() {
                        if (mGone) return;
                        mAdding = false;
                        Toast.makeText(FilesActivity.this, n == chosen.size()
                                ? (n == 1 ? "Added 1 file" : "Added " + n + " files")
                                : "Added " + n + " of " + chosen.size() + " files",
                                Toast.LENGTH_SHORT).show();
                        load();
                    }
                });
            }
        });
    }

    // Copy the chosen file `from` into a document the provider makes in `folder`. A document
    // that was made but not filled is deleted.
    private boolean copyIn(Uri from, String folder) {
        final ContentResolver cr = getContentResolver();
        Uri made = null;
        try {
            String name = null;
            try (Cursor c = cr.query(from, new String[] {OpenableColumns.DISPLAY_NAME},
                    null, null, null)) {
                if (c != null && c.moveToFirst()) name = c.getString(0);
            }
            if (name == null || name.isEmpty()) name = from.getLastPathSegment();
            String type = cr.getType(from);
            if (type == null) type = "application/octet-stream";
            made = DocumentsContract.createDocument(cr,
                    DocumentsContract.buildDocumentUri(mAuthority, folder), type, name);
            if (made == null) return false;
            try (InputStream in = cr.openInputStream(from);
                 OutputStream out = cr.openOutputStream(made, "w")) {
                if (in == null || out == null) throw new java.io.IOException("not opened");
                final byte[] buf = new byte[64 * 1024];
                for (int n; (n = in.read(buf)) > 0; ) out.write(buf, 0, n);
            }
            return true;
        } catch (Exception e) {
            Log.w(TAG, "files: a file was not added (" + e.getClass().getSimpleName() + ")");
            if (made != null) {
                try {
                    DocumentsContract.deleteDocument(cr, made);
                } catch (Exception ignored) {
                    // The provider keeps what it has.
                }
            }
            return false;
        }
    }

    private static String string(Cursor c, String column) {
        final int i = c.getColumnIndex(column);
        return i >= 0 ? c.getString(i) : null;
    }

    private final class Rows extends BaseAdapter {
        @Override public int getCount() { return mShown.size(); }
        @Override public Object getItem(int i) { return mShown.get(i); }
        @Override public long getItemId(int i) { return i; }
        @Override public View getView(int i, View reuse, ViewGroup parent) {
            final View row = reuse != null ? reuse : getLayoutInflater().inflate(
                    android.R.layout.simple_list_item_2, parent, false);
            final Entry e = mShown.get(i);
            ((TextView) row.findViewById(android.R.id.text1)).setText(e.name);
            ((TextView) row.findViewById(android.R.id.text2)).setText(e.dir ? "Folder"
                    : e.size >= 0 ? Formatter.formatShortFileSize(FilesActivity.this, e.size)
                    : "");
            return row;
        }
    }

    private void up() {
        // The first level is where the app asked to start; above it is the app.
        if (mPath.size() > 1) {
            mPath.remove(mPath.size() - 1);
            load();
        } else {
            finish();
        }
    }

    @Override public void onBackPressed() { up(); }

    @Override public boolean onOptionsItemSelected(MenuItem item) {
        if (item.getItemId() == android.R.id.home) {
            up();
            return true;
        }
        if (item.getItemId() == ADD) {
            chooseFilesToAdd();
            return true;
        }
        return super.onOptionsItemSelected(item);
    }

    @Override protected void onDestroy() {
        mGone = true;
        mWorker.shutdownNow();
        super.onDestroy();
    }
}
