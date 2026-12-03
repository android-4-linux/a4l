// SPDX-License-Identifier: Apache-2.0
// Provenance: a4l host-integration seam; Intent.ACTION_GET_CONTENT, ACTION_OPEN_DOCUMENT and
// ACTION_CREATE_DOCUMENT answered by xdg-desktop-portal's FileChooser (OpenFile, SaveFile),
// the chosen files served through a content provider of a4l's own. Android SDK documentation
// and the freedesktop portal spec. No GPL-3.0 sources.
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
 * <p>With no portal on the host (the native is unbound, or the portal does not answer) the
 * request is answered as cancelled, as when the user backs out of the picker.
 */
public final class HostFiles {
    private HostFiles() {}

    static final String AUTHORITY = "org.acl.files";

    // Bound by svc/share (register_file_chooser_natives). The chosen paths; an empty array if
    // the user cancelled; null where no portal answered. Waits for the user: never on the main
    // thread.
    private static native String[] nChoose(boolean save, String title, String[] mimeTypes,
                                           boolean multiple, String currentName);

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
                || android.content.Intent.ACTION_CREATE_DOCUMENT.equals(action) ? ask : null;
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
        final boolean multiple = !save
                && ask.getBooleanExtra(android.content.Intent.EXTRA_ALLOW_MULTIPLE, false);
        final java.util.List<String> types = new java.util.ArrayList<>();
        final String[] extra = ask.getStringArrayExtra(android.content.Intent.EXTRA_MIME_TYPES);
        if (extra != null) {
            for (String t : extra) if (t != null) types.add(t);
        }
        if (types.isEmpty() && ask.getType() != null) types.add(ask.getType());
        final String name = save ? ask.getStringExtra(android.content.Intent.EXTRA_TITLE) : null;
        final CharSequence chooserTitle = intent != ask
                ? intent.getCharSequenceExtra(android.content.Intent.EXTRA_TITLE) : null;
        final String title = chooserTitle != null ? chooserTitle.toString()
                : save ? "Save" : "Open";
        final android.content.Context app = activity.getApplicationContext();
        final Thread t = new Thread(() -> {
            String[] paths;
            try {
                paths = nChoose(save, title, types.toArray(new String[0]), multiple,
                        name == null ? "" : name);
            } catch (Throwable e) {
                paths = null;  // native not bound: no portal
            }
            if (paths == null) {
                System.out.println("acl HostFiles: no file chooser on the host; "
                        + ask.getAction() + " answered as cancelled");
            }
            final android.content.Intent result = paths == null || paths.length == 0
                    ? null : resultFor(app, paths, save);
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
    private static java.io.File sStore;

    private static void load(android.content.Context c) {
        if (sPaths != null) return;
        sPaths = new java.util.ArrayList<>();
        sTaken = new java.util.HashSet<>();
        if (c == null) return;
        sStore = new java.io.File(c.getApplicationInfo().dataDir, "a4l-chosen-files");
        try (java.io.BufferedReader in = new java.io.BufferedReader(new java.io.InputStreamReader(
                new java.io.FileInputStream(sStore), java.nio.charset.StandardCharsets.UTF_8))) {
            String line;
            while ((line = in.readLine()) != null) {
                final int tab = line.indexOf('\t');
                if (tab <= 0) continue;
                sPaths.add(line.substring(tab + 1));
                if (line.charAt(0) == 'p') sTaken.add(sPaths.size());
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
                out.write(sTaken.contains(i + 1) ? "p\t" : "c\t");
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
        if (path == null || path.indexOf('\n') >= 0) return null;
        int n;
        synchronized (sLock) {
            load(c);
            n = sPaths.indexOf(path) + 1;
            if (n == 0) {
                sPaths.add(path);
                n = sPaths.size();
                save();
            }
        }
        install(c);
        return new android.net.Uri.Builder().scheme("content").authority(AUTHORITY)
                .appendPath(Integer.toString(n))
                .appendPath(new java.io.File(path).getName()).build();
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
                return n >= 1 && n <= sPaths.size() ? sPaths.get(n - 1) : null;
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
        final String p = pathOf(uri);
        if (p == null) return;
        synchronized (sLock) {
            final int n = sPaths.indexOf(p) + 1;
            if (n > 0 && (take ? sTaken.add(n) : sTaken.remove(n))) save();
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
                out.add(new android.content.UriPermission(new android.net.Uri.Builder()
                        .scheme("content").authority(AUTHORITY)
                        .appendPath(Integer.toString(n))
                        .appendPath(new java.io.File(p).getName()).build(),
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
            synchronized (HostBootstrap.sProviderByAuthority) {
                HostBootstrap.sProviderByAuthority.put(AUTHORITY, cp);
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
}
