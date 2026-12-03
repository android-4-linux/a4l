// SPDX-License-Identifier: Apache-2.0
// Provenance: a4l host-integration seam; Intent.ACTION_GET_CONTENT, ACTION_OPEN_DOCUMENT,
// ACTION_CREATE_DOCUMENT and ACTION_OPEN_DOCUMENT_TREE answered by the host's file chooser
// (xdg-desktop-portal's FileChooser, or zenity), the chosen files served through a content
// provider of a4l's own and the chosen folders through a DocumentsProvider. Android SDK
// documentation and the freedesktop portal spec. No GPL-3.0 sources.
package org.acl.internal;

/**
 * The files an app asks the user for. On Android an app that wants a file to open, or a place to
 * save one, starts the system's file picker for a result; a4l has no picker of its own and asks
 * the desktop's instead, through its file chooser portal. The files the user chooses reach the
 * app as {@code content://org.acl.files/...} addresses that this provider serves: the app opens,
 * reads and writes them, and asks their name and size, as it would of any document. Only a file
 * the user chose is served, and it stays served across runs: the choices are kept in the app's
 * data directory.
 *
 * <p>A folder the user chooses (ACTION_OPEN_DOCUMENT_TREE) reaches the app as a tree address,
 * {@code content://org.acl.folders/tree/<n>}, served by a DocumentsProvider: the app lists it,
 * and makes, renames, deletes, reads and writes what is in it, through DocumentsContract as on
 * Android. Nothing outside the folder is reached through it.
 *
 * <p>With no portal on the host (the native is unbound, or the portal does not answer) the
 * request is answered as cancelled, as when the user backs out of the picker.
 */
public final class HostFiles {
    private HostFiles() {}

    static final String AUTHORITY = "org.acl.files";
    static final String FOLDERS = "org.acl.folders";

    // Bound by svc/share (register_file_chooser_natives). The chosen paths; an empty array if
    // the user cancelled; null where no portal answered. Waits for the user: never on the main
    // thread.
    private static native String[] nChoose(boolean save, String title, String[] mimeTypes,
                                           boolean multiple, String currentName,
                                           boolean directory);

    /** The picker request this intent is, unwrapped from a chooser; null if it is none. */
    static android.content.Intent pickRequest(android.content.Intent intent) {
        if (intent == null) return null;
        android.content.Intent ask = intent;
        if (android.content.Intent.ACTION_CHOOSER.equals(intent.getAction())) {
            try {
                final android.os.Parcelable p =
                        intent.getParcelableExtra(android.content.Intent.EXTRA_INTENT);
                ask = p instanceof android.content.Intent ? (android.content.Intent) p : null;
            } catch (Throwable t) {
                ask = null;
            }
            if (ask == null) return null;
        }
        final String action = ask.getAction();
        if (ask.getComponent() != null) return null;
        return android.content.Intent.ACTION_GET_CONTENT.equals(action)
                || android.content.Intent.ACTION_OPEN_DOCUMENT.equals(action)
                || android.content.Intent.ACTION_CREATE_DOCUMENT.equals(action)
                || android.content.Intent.ACTION_OPEN_DOCUMENT_TREE.equals(action) ? ask : null;
    }

    /** A picker the host has, for resolveActivity: the portal's, under a4l's name. */
    static android.content.pm.ResolveInfo resolveInfo() {
        final android.content.pm.ResolveInfo ri = new android.content.pm.ResolveInfo();
        final android.content.pm.ActivityInfo ai = new android.content.pm.ActivityInfo();
        ai.packageName = AUTHORITY;
        ai.name = AUTHORITY + ".ChooserActivity";
        ai.exported = true;
        ai.enabled = true;
        final android.content.pm.ApplicationInfo app = new android.content.pm.ApplicationInfo();
        app.packageName = AUTHORITY;
        ai.applicationInfo = app;
        ri.activityInfo = ai;
        ri.resolvePackageName = AUTHORITY;
        return ri;
    }

    /**
     * Answer an Activity's request for a file: the portal's dialog is shown, and the result goes
     * back through Activity.dispatchActivityResult to the activity or to the fragment {@code who}
     * names, as the system picker's does. False if the intent is no such request.
     */
    static boolean pick(final android.app.Activity activity, final String who,
                        android.content.Intent intent, final int requestCode) {
        final android.content.Intent ask = pickRequest(intent);
        if (ask == null || activity == null || requestCode < 0) return false;
        final boolean save = android.content.Intent.ACTION_CREATE_DOCUMENT.equals(ask.getAction());
        final boolean folder =
                android.content.Intent.ACTION_OPEN_DOCUMENT_TREE.equals(ask.getAction());
        final boolean multiple = !save && !folder
                && ask.getBooleanExtra(android.content.Intent.EXTRA_ALLOW_MULTIPLE, false);
        final java.util.List<String> types = new java.util.ArrayList<>();
        final String[] extra = folder ? null
                : ask.getStringArrayExtra(android.content.Intent.EXTRA_MIME_TYPES);
        if (extra != null) {
            for (String t : extra) if (t != null) types.add(t);
        }
        if (!folder && types.isEmpty() && ask.getType() != null) types.add(ask.getType());
        final String name = save ? ask.getStringExtra(android.content.Intent.EXTRA_TITLE) : null;
        final CharSequence chooserTitle = intent != ask
                ? intent.getCharSequenceExtra(android.content.Intent.EXTRA_TITLE) : null;
        final String title = chooserTitle != null ? chooserTitle.toString()
                : save ? "Save" : folder ? "Choose a folder" : "Open";
        final android.content.Context app = activity.getApplicationContext();
        final Thread t = new Thread(() -> {
            String[] paths;
            try {
                paths = nChoose(save, title, types.toArray(new String[0]), multiple,
                        name == null ? "" : name, folder);
            } catch (Throwable e) {
                paths = null;  // native not bound: no portal
            }
            if (paths == null) {
                System.out.println("acl HostFiles: no file chooser on the host; "
                        + ask.getAction() + " answered as cancelled");
            }
            final android.content.Intent result = paths == null || paths.length == 0 ? null
                    : folder ? resultForFolder(app, paths[0]) : resultFor(app, paths, save);
            new android.os.Handler(android.os.Looper.getMainLooper()).post(() ->
                    deliver(activity, who, requestCode, result));
        }, "a4l-file-chooser");
        t.setDaemon(true);
        t.start();
        return true;
    }

    // The result the system picker gives: the first file as the data, all of them as clip data,
    // with read and write granted (persistably, for OPEN_DOCUMENT and CREATE_DOCUMENT).
    private static android.content.Intent resultFor(android.content.Context c, String[] paths,
                                                    boolean save) {
        final android.content.Intent r = new android.content.Intent();
        android.content.ClipData clip = null;
        for (String p : paths) {
            final android.net.Uri uri = uriFor(c, p);
            if (uri == null) continue;
            if (r.getData() == null) r.setData(uri);
            final android.content.ClipData.Item item = new android.content.ClipData.Item(uri);
            if (clip == null) {
                clip = new android.content.ClipData(null, new String[]{typeOf(p)}, item);
            } else {
                clip.addItem(item);
            }
        }
        if (r.getData() == null) return null;
        if (clip != null) r.setClipData(clip);
        r.addFlags(android.content.Intent.FLAG_GRANT_READ_URI_PERMISSION
                | android.content.Intent.FLAG_GRANT_WRITE_URI_PERMISSION
                | android.content.Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION);
        return r;
    }

    // The result the system picker gives for a folder: its tree address, with read and write
    // granted to it and everything under it.
    private static android.content.Intent resultForFolder(android.content.Context c,
                                                          String path) {
        final int n = numberFor(c, path, true);
        if (n <= 0) return null;
        final android.content.Intent r = new android.content.Intent();
        r.setData(android.provider.DocumentsContract.buildTreeDocumentUri(FOLDERS,
                Integer.toString(n)));
        r.addFlags(android.content.Intent.FLAG_GRANT_READ_URI_PERMISSION
                | android.content.Intent.FLAG_GRANT_WRITE_URI_PERMISSION
                | android.content.Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION
                | android.content.Intent.FLAG_GRANT_PREFIX_URI_PERMISSION);
        return r;
    }

    private static void deliver(android.app.Activity a, String who, int requestCode,
                                android.content.Intent result) {
        final int code = result != null ? android.app.Activity.RESULT_OK
                : android.app.Activity.RESULT_CANCELED;
        try {
            final java.lang.reflect.Method dispatch = android.app.Activity.class.getDeclaredMethod(
                    "dispatchActivityResult", String.class, int.class, int.class,
                    android.content.Intent.class, String.class);
            dispatch.setAccessible(true);
            dispatch.invoke(a, who, requestCode, code, result, "file chooser");
        } catch (Throwable t) {
            final Throwable cause = t instanceof java.lang.reflect.InvocationTargetException
                    && t.getCause() != null ? t.getCause() : t;
            System.err.println("acl HostFiles: the result did not reach the app: " + cause);
        }
    }

    // ---- The files chosen, kept across runs ------------------------------------------------

    private static final Object sLock = new Object();
    private static java.util.List<String> sPaths;           // index + 1 is the file's number
    private static java.util.Set<Integer> sTaken;           // numbers persisted by the app
    private static java.util.Set<Integer> sFolders;         // numbers that are folders
    private static java.io.File sStore;

    private static void load(android.content.Context c) {
        if (sPaths != null) return;
        sPaths = new java.util.ArrayList<>();
        sTaken = new java.util.HashSet<>();
        sFolders = new java.util.HashSet<>();
        if (c == null) return;
        sStore = new java.io.File(c.getApplicationInfo().dataDir, "a4l-chosen-files");
        try (java.io.BufferedReader in = new java.io.BufferedReader(new java.io.InputStreamReader(
                new java.io.FileInputStream(sStore), java.nio.charset.StandardCharsets.UTF_8))) {
            String line;
            while ((line = in.readLine()) != null) {
                final int tab = line.indexOf('\t');
                if (tab <= 0) continue;
                // Flags, a tab, the path: p persisted, d a folder, c neither.
                final String flags = line.substring(0, tab);
                sPaths.add(line.substring(tab + 1));
                if (flags.indexOf('p') >= 0) sTaken.add(sPaths.size());
                if (flags.indexOf('d') >= 0) sFolders.add(sPaths.size());
            }
        } catch (java.io.FileNotFoundException none) {
            // Nothing chosen yet.
        } catch (java.io.IOException e) {
            System.err.println("acl HostFiles: " + sStore + " unreadable: " + e);
        }
    }

    // Written whole to a new file and moved over the old, so a crash leaves one or the other.
    private static void save() {
        if (sStore == null) return;
        final java.io.File tmp = new java.io.File(sStore.getPath() + ".new");
        try (java.io.Writer out = new java.io.OutputStreamWriter(
                new java.io.FileOutputStream(tmp), java.nio.charset.StandardCharsets.UTF_8)) {
            for (int i = 0; i < sPaths.size(); i++) {
                final String flags = (sTaken.contains(i + 1) ? "p" : "")
                        + (sFolders.contains(i + 1) ? "d" : "");
                out.write(flags.isEmpty() ? "c" : flags);
                out.write('\t');
                out.write(sPaths.get(i));
                out.write('\n');
            }
        } catch (java.io.IOException e) {
            System.err.println("acl HostFiles: " + tmp + " not written: " + e);
            return;
        }
        if (!tmp.renameTo(sStore)) System.err.println("acl HostFiles: " + sStore + " not replaced");
    }

    // The address a chosen file is served at: its number, then its name for the app to show.
    static android.net.Uri uriFor(android.content.Context c, String path) {
        final int n = numberFor(c, path, false);
        if (n <= 0) return null;
        return new android.net.Uri.Builder().scheme("content").authority(AUTHORITY)
                .appendPath(Integer.toString(n))
                .appendPath(new java.io.File(path).getName()).build();
    }

    // The number a chosen file or folder is kept under: the one it has, or a new one.
    static int numberFor(android.content.Context c, String path, boolean folder) {
        if (path == null || path.isEmpty() || path.indexOf('\n') >= 0) return 0;
        int n = 0;
        synchronized (sLock) {
            load(c);
            for (int i = 0; i < sPaths.size(); i++) {
                if (sPaths.get(i).equals(path) && sFolders.contains(i + 1) == folder) {
                    n = i + 1;
                    break;
                }
            }
            if (n == 0) {
                sPaths.add(path);
                n = sPaths.size();
                if (folder) sFolders.add(n);
                save();
            }
        }
        install(c);
        return n;
    }

    // The folder kept under number `n`; null if there is none.
    static String folderOf(int n) {
        synchronized (sLock) {
            load(HostBootstrap.sAppContext);
            return n >= 1 && n <= sPaths.size() && sFolders.contains(n) ? sPaths.get(n - 1) : null;
        }
    }

    // The path behind an address this provider gave out; null for any other.
    static String pathOf(android.net.Uri uri) {
        if (uri == null || !AUTHORITY.equals(uri.getAuthority())) return null;
        final java.util.List<String> seg = uri.getPathSegments();
        if (seg.isEmpty()) return null;
        try {
            final int n = Integer.parseInt(seg.get(0));
            synchronized (sLock) {
                load(HostBootstrap.sAppContext);
                return n >= 1 && n <= sPaths.size() && !sFolders.contains(n)
                        ? sPaths.get(n - 1) : null;
            }
        } catch (NumberFormatException e) {
            return null;
        }
    }

    static String typeOf(String path) {
        final String name = new java.io.File(path).getName();
        final int dot = name.lastIndexOf('.');
        String type = null;
        if (dot >= 0) {
            try {
                type = android.webkit.MimeTypeMap.getSingleton().getMimeTypeFromExtension(
                        name.substring(dot + 1).toLowerCase(java.util.Locale.ROOT));
            } catch (Throwable ignored) {
                type = null;
            }
        }
        return type != null ? type : "application/octet-stream";
    }

    // ---- URI grants (ContentResolver.takePersistableUriPermission and friends) ------------

    static void persist(android.net.Uri uri, boolean take) {
        if (uri == null) return;
        int n = 0;
        if (FOLDERS.equals(uri.getAuthority())) {
            try {
                n = FolderProvider.numberOf(
                        android.provider.DocumentsContract.getTreeDocumentId(uri));
            } catch (RuntimeException e) {
                n = 0;
            }
            if (folderOf(n) == null) return;
        } else {
            if (pathOf(uri) == null) return;
            n = Integer.parseInt(uri.getPathSegments().get(0));
        }
        synchronized (sLock) {
            if (take ? sTaken.add(n) : sTaken.remove(n)) save();
        }
    }

    // The addresses the app has persisted, as getPersistedUriPermissions lists them.
    static java.util.List<android.content.UriPermission> persisted() {
        final java.util.List<android.content.UriPermission> out = new java.util.ArrayList<>();
        synchronized (sLock) {
            load(HostBootstrap.sAppContext);
            for (int n : sTaken) {
                if (n < 1 || n > sPaths.size()) continue;
                final String p = sPaths.get(n - 1);
                final android.net.Uri uri = sFolders.contains(n)
                        ? android.provider.DocumentsContract.buildTreeDocumentUri(FOLDERS,
                                Integer.toString(n))
                        : new android.net.Uri.Builder().scheme("content").authority(AUTHORITY)
                                .appendPath(Integer.toString(n))
                                .appendPath(new java.io.File(p).getName()).build();
                out.add(new android.content.UriPermission(uri,
                        android.content.Intent.FLAG_GRANT_READ_URI_PERMISSION
                                | android.content.Intent.FLAG_GRANT_WRITE_URI_PERMISSION,
                        System.currentTimeMillis()));
            }
        }
        return out;
    }

    /** IUriGrantsManager: persisting a grant is kept; the persisted ones are listed. */
    static Object uriGrants(Class<?> iface) {
        return java.lang.reflect.Proxy.newProxyInstance(iface.getClassLoader(),
                new Class<?>[]{iface}, (p, m, a) -> {
                    switch (m.getName()) {
                        case "takePersistableUriPermission":
                            persist((android.net.Uri) a[0], true);
                            return null;
                        case "releasePersistableUriPermission":
                            persist((android.net.Uri) a[0], false);
                            return null;
                        case "getUriPermissions":
                        case "getGrantedUriPermissions":
                            // Incoming: the grants this app holds, the files it was given.
                            // It grants none to others.
                            return new android.content.pm.ParceledListSlice<>(
                                    "getUriPermissions".equals(m.getName())
                                            && Boolean.TRUE.equals(a[1])
                                            ? persisted() : java.util.Collections.emptyList());
                        default:
                            final Class<?> rt = m.getReturnType();
                            if (rt == boolean.class) return false;
                            if (rt == int.class) return 0;
                            return null;
                    }
                });
    }

    // ---- The provider ----------------------------------------------------------------------

    private static volatile boolean sInstalled;

    private static void install(android.content.Context c) {
        if (sInstalled || c == null) return;
        synchronized (HostFiles.class) {
            if (sInstalled) return;
            final Provider cp = new Provider();
            final android.content.pm.ProviderInfo info = new android.content.pm.ProviderInfo();
            info.name = Provider.class.getName();
            info.authority = AUTHORITY;
            info.packageName = c.getPackageName();
            info.applicationInfo = c.getApplicationInfo();
            info.exported = false;
            info.grantUriPermissions = true;
            cp.attachInfo(c, info);
            // A DocumentsProvider is exported, grants URI permissions and is protected by
            // MANAGE_DOCUMENTS, or it refuses to attach.
            final FolderProvider fp = new FolderProvider();
            final android.content.pm.ProviderInfo folders = new android.content.pm.ProviderInfo();
            folders.name = FolderProvider.class.getName();
            folders.authority = FOLDERS;
            folders.packageName = c.getPackageName();
            folders.applicationInfo = c.getApplicationInfo();
            folders.exported = true;
            folders.grantUriPermissions = true;
            folders.readPermission = android.Manifest.permission.MANAGE_DOCUMENTS;
            folders.writePermission = android.Manifest.permission.MANAGE_DOCUMENTS;
            fp.attachInfo(c, folders);
            synchronized (HostBootstrap.sProviderByAuthority) {
                HostBootstrap.sProviderByAuthority.put(AUTHORITY, cp);
                HostBootstrap.sProviderByAuthority.put(FOLDERS, fp);
            }
            sInstalled = true;
        }
    }

    /** Installs the provider at start, so addresses kept from an earlier run open. */
    static void installAtStart(android.content.Context c) {
        try {
            install(c);
        } catch (Throwable t) {
            System.err.println("acl HostFiles: provider not installed: " + t);
        }
    }

    /** Serves the chosen files: their name, size and type, and the file itself. */
    public static final class Provider extends android.content.ContentProvider {
        @Override public boolean onCreate() { return true; }

        private static java.io.File fileOf(android.net.Uri uri) throws java.io.FileNotFoundException {
            final String p = pathOf(uri);
            if (p == null) throw new java.io.FileNotFoundException("not a chosen file: " + uri);
            return new java.io.File(p);
        }

        @Override public android.database.Cursor query(android.net.Uri uri, String[] projection,
                String selection, String[] selectionArgs, String sortOrder) {
            final String p = pathOf(uri);
            if (p == null) return null;
            final java.io.File f = new java.io.File(p);
            final String[] cols = projection != null ? projection : new String[]{
                    android.provider.OpenableColumns.DISPLAY_NAME,
                    android.provider.OpenableColumns.SIZE};
            final android.database.MatrixCursor c = new android.database.MatrixCursor(cols, 1);
            final Object[] row = new Object[cols.length];
            for (int i = 0; i < cols.length; i++) {
                switch (cols[i]) {
                    case android.provider.OpenableColumns.DISPLAY_NAME:
                        row[i] = f.getName();
                        break;
                    case android.provider.OpenableColumns.SIZE:
                        row[i] = f.isFile() ? f.length() : null;
                        break;
                    case android.provider.DocumentsContract.Document.COLUMN_MIME_TYPE:
                        row[i] = typeOf(p);
                        break;
                    case android.provider.DocumentsContract.Document.COLUMN_LAST_MODIFIED:
                        row[i] = f.lastModified();
                        break;
                    case android.provider.DocumentsContract.Document.COLUMN_DOCUMENT_ID:
                        row[i] = uri.getPathSegments().get(0);
                        break;
                    case android.provider.DocumentsContract.Document.COLUMN_FLAGS:
                        row[i] = android.provider.DocumentsContract.Document.FLAG_SUPPORTS_WRITE;
                        break;
                    default:
                        row[i] = null;
                }
            }
            c.addRow(row);
            return c;
        }

        @Override public String getType(android.net.Uri uri) {
            final String p = pathOf(uri);
            return p != null ? typeOf(p) : null;
        }

        @Override public android.os.ParcelFileDescriptor openFile(android.net.Uri uri, String mode)
                throws java.io.FileNotFoundException {
            return android.os.ParcelFileDescriptor.open(fileOf(uri),
                    android.os.ParcelFileDescriptor.parseMode(mode == null ? "r" : mode));
        }

        @Override public android.net.Uri insert(android.net.Uri uri,
                android.content.ContentValues values) {
            return null;
        }

        @Override public int delete(android.net.Uri uri, String selection, String[] args) {
            return 0;
        }

        @Override public int update(android.net.Uri uri, android.content.ContentValues values,
                String selection, String[] args) {
            return 0;
        }
    }

    /**
     * Serves the chosen folders and what is in them. A document is "<n>" for the folder kept
     * under number n, or "<n>/<path inside it>". A path that would leave the folder ("..", an
     * empty or "." part) is not a document.
     */
    public static final class FolderProvider extends android.provider.DocumentsProvider {
        private static final String[] DOCUMENT_COLUMNS = {
                android.provider.DocumentsContract.Document.COLUMN_DOCUMENT_ID,
                android.provider.DocumentsContract.Document.COLUMN_MIME_TYPE,
                android.provider.DocumentsContract.Document.COLUMN_DISPLAY_NAME,
                android.provider.DocumentsContract.Document.COLUMN_LAST_MODIFIED,
                android.provider.DocumentsContract.Document.COLUMN_FLAGS,
                android.provider.DocumentsContract.Document.COLUMN_SIZE,
        };

        @Override public boolean onCreate() { return true; }

        static int numberOf(String docId) {
            final int slash = docId.indexOf('/');
            return Integer.parseInt(slash < 0 ? docId : docId.substring(0, slash));
        }

        // The file a document is, inside its folder.
        static java.io.File fileOf(String docId) throws java.io.FileNotFoundException {
            if (docId == null) throw new java.io.FileNotFoundException("no document");
            final int slash = docId.indexOf('/');
            final String root;
            try {
                root = folderOf(numberOf(docId));
            } catch (NumberFormatException e) {
                throw new java.io.FileNotFoundException("not a document: " + docId);
            }
            if (root == null) throw new java.io.FileNotFoundException("not a chosen folder: " + docId);
            java.io.File f = new java.io.File(root);
            if (slash < 0) return f;
            for (String part : docId.substring(slash + 1).split("/", -1)) {
                if (part.isEmpty() || part.equals(".") || part.equals("..")) {
                    throw new java.io.FileNotFoundException("not inside the folder: " + docId);
                }
                f = new java.io.File(f, part);
            }
            return f;
        }

        private static String childId(String parentId, String name) {
            return parentId + "/" + name;
        }

        private static String mimeOf(java.io.File f) {
            return f.isDirectory() ? android.provider.DocumentsContract.Document.MIME_TYPE_DIR
                    : typeOf(f.getPath());
        }

        private static void addRow(android.database.MatrixCursor c, String[] cols, String id,
                                   java.io.File f) {
            final Object[] row = new Object[cols.length];
            final boolean dir = f.isDirectory();
            for (int i = 0; i < cols.length; i++) {
                switch (cols[i]) {
                    case android.provider.DocumentsContract.Document.COLUMN_DOCUMENT_ID:
                        row[i] = id;
                        break;
                    case android.provider.DocumentsContract.Document.COLUMN_MIME_TYPE:
                        row[i] = mimeOf(f);
                        break;
                    case android.provider.DocumentsContract.Document.COLUMN_DISPLAY_NAME:
                        row[i] = f.getName();
                        break;
                    case android.provider.DocumentsContract.Document.COLUMN_LAST_MODIFIED:
                        row[i] = f.lastModified();
                        break;
                    case android.provider.DocumentsContract.Document.COLUMN_FLAGS:
                        int flags = android.provider.DocumentsContract.Document.FLAG_SUPPORTS_DELETE
                                | android.provider.DocumentsContract.Document.FLAG_SUPPORTS_RENAME;
                        flags |= dir
                                ? android.provider.DocumentsContract.Document.FLAG_DIR_SUPPORTS_CREATE
                                : android.provider.DocumentsContract.Document.FLAG_SUPPORTS_WRITE;
                        row[i] = flags;
                        break;
                    case android.provider.DocumentsContract.Document.COLUMN_SIZE:
                        row[i] = dir ? null : f.length();
                        break;
                    default:
                        row[i] = null;
                }
            }
            c.addRow(row);
        }

        // No roots: the folders are reached only through the tree addresses given out.
        @Override public android.database.Cursor queryRoots(String[] projection) {
            return new android.database.MatrixCursor(projection != null ? projection
                    : new String[]{android.provider.DocumentsContract.Root.COLUMN_ROOT_ID});
        }

        @Override public android.database.Cursor queryDocument(String docId, String[] projection)
                throws java.io.FileNotFoundException {
            final java.io.File f = fileOf(docId);
            if (!f.exists()) throw new java.io.FileNotFoundException(docId);
            final String[] cols = projection != null ? projection : DOCUMENT_COLUMNS;
            final android.database.MatrixCursor c = new android.database.MatrixCursor(cols, 1);
            addRow(c, cols, docId, f);
            return c;
        }

        @Override public android.database.Cursor queryChildDocuments(String parentId,
                String[] projection, String sortOrder) throws java.io.FileNotFoundException {
            final java.io.File dir = fileOf(parentId);
            final String[] cols = projection != null ? projection : DOCUMENT_COLUMNS;
            final android.database.MatrixCursor c = new android.database.MatrixCursor(cols);
            final String[] names = dir.list();
            if (names == null) {
                if (!dir.isDirectory()) throw new java.io.FileNotFoundException(parentId);
                return c;
            }
            java.util.Arrays.sort(names);
            for (String name : names) addRow(c, cols, childId(parentId, name), new java.io.File(dir, name));
            return c;
        }

        @Override public android.os.ParcelFileDescriptor openDocument(String docId, String mode,
                android.os.CancellationSignal signal) throws java.io.FileNotFoundException {
            final java.io.File f = fileOf(docId);
            if (f.isDirectory()) throw new java.io.FileNotFoundException("a folder: " + docId);
            return android.os.ParcelFileDescriptor.open(f,
                    android.os.ParcelFileDescriptor.parseMode(mode == null ? "r" : mode));
        }

        @Override public boolean isChildDocument(String parentId, String docId) {
            try {
                fileOf(docId);
            } catch (java.io.FileNotFoundException e) {
                return false;
            }
            return docId.startsWith(parentId + "/");
        }

        // As Android's own storage provider: the type's extension added to a file's name when
        // it has none, and " (1)", " (2)", ... before the extension while the name is taken.
        private static java.io.File unique(java.io.File dir, String mime, String name)
                throws java.io.FileNotFoundException {
            if (name == null || name.isEmpty() || name.equals(".") || name.equals("..")
                    || name.indexOf('/') >= 0 || name.indexOf('\0') >= 0) {
                throw new java.io.FileNotFoundException("not a name: " + name);
            }
            String base = name;
            String ext = "";
            final boolean folder =
                    android.provider.DocumentsContract.Document.MIME_TYPE_DIR.equals(mime);
            if (!folder) {
                final int dot = name.lastIndexOf('.');
                if (dot > 0) {
                    base = name.substring(0, dot);
                    ext = name.substring(dot);
                } else if (mime != null) {
                    final String e = android.webkit.MimeTypeMap.getSingleton()
                            .getExtensionFromMimeType(mime);
                    if (e != null) ext = "." + e;
                }
            }
            java.io.File f = new java.io.File(dir, base + ext);
            for (int i = 1; f.exists(); i++) {
                if (i > 32) throw new java.io.FileNotFoundException("no free name for " + name);
                f = new java.io.File(dir, base + " (" + i + ")" + ext);
            }
            return f;
        }

        @Override public String createDocument(String parentId, String mime, String name)
                throws java.io.FileNotFoundException {
            final java.io.File dir = fileOf(parentId);
            if (!dir.isDirectory()) throw new java.io.FileNotFoundException("not a folder: " + parentId);
            final java.io.File f = unique(dir, mime, name);
            boolean made;
            try {
                made = android.provider.DocumentsContract.Document.MIME_TYPE_DIR.equals(mime)
                        ? f.mkdir() : f.createNewFile();
            } catch (java.io.IOException e) {
                made = false;
            }
            if (!made) throw new IllegalStateException("could not make " + f);
            return childId(parentId, f.getName());
        }

        @Override public String renameDocument(String docId, String name)
                throws java.io.FileNotFoundException {
            if (docId.indexOf('/') < 0) {
                throw new UnsupportedOperationException("the chosen folder keeps its name");
            }
            final java.io.File f = fileOf(docId);
            final java.io.File to = unique(f.getParentFile(),
                    f.isDirectory() ? android.provider.DocumentsContract.Document.MIME_TYPE_DIR
                            : null, name);
            if (!f.renameTo(to)) throw new IllegalStateException("could not rename " + f);
            return childId(docId.substring(0, docId.lastIndexOf('/')), to.getName());
        }

        @Override public void deleteDocument(String docId) throws java.io.FileNotFoundException {
            if (docId.indexOf('/') < 0) {
                throw new UnsupportedOperationException("the chosen folder is not deleted");
            }
            if (!delete(fileOf(docId))) throw new IllegalStateException("could not delete " + docId);
        }

        // A folder with what is in it. A link is removed, not followed.
        private static boolean delete(java.io.File f) {
            if (f.isDirectory() && !java.nio.file.Files.isSymbolicLink(f.toPath())) {
                final java.io.File[] in = f.listFiles();
                if (in != null) for (java.io.File e : in) if (!delete(e)) return false;
            }
            return f.delete();
        }

        @Override public String getDocumentType(String docId) throws java.io.FileNotFoundException {
            return mimeOf(fileOf(docId));
        }
    }
}
