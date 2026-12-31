// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code; android.content.IContentService and
// android.database.IContentObserver as AOSP's frameworks/base declares them (Apache-2.0), and
// ContentResolver.notifyChange / registerContentObserver as the Android SDK documents their
// matching (a change to a URI reaches observers of that URI, of its descendants, and of its
// ancestors that asked for descendants). No GPL-3.0 sources.
package org.acl.internal;

import android.database.IContentObserver;
import android.net.Uri;
import java.util.ArrayList;
import java.util.List;

/**
 * The content service ContentResolver.registerContentObserver and notifyChange talk to, in the
 * app's process: Android's is in system_server, behind Binder, which a4l does not have. Before
 * this a4l gave ContentResolver a stand-in that dropped every observer, so no app heard of any
 * change: neither of its own providers' (notifyChange) nor of a setting a4l changes. The calls
 * about syncs go to AccountSync; every other call answers its type's default.
 */
public final class ContentObservers {
    private ContentObservers() {}

    private static final class Entry {
        final Uri uri;
        final boolean descendants;
        final IContentObserver observer;
        final int user;
        Entry(Uri uri, boolean descendants, IContentObserver observer, int user) {
            this.uri = uri;
            this.descendants = descendants;
            this.observer = observer;
            this.user = user;
        }
    }

    private static final List<Entry> sEntries = new ArrayList<>();
    private static final List<Runnable> sOnRegister = new ArrayList<>();

    /** The IContentService for ContentResolver.sContentService. */
    static Object service() {
        final Class<?> iface;
        try {
            iface = Class.forName("android.content.IContentService");
        } catch (ClassNotFoundException e) {
            return null;
        }
        return java.lang.reflect.Proxy.newProxyInstance(iface.getClassLoader(),
                new Class<?>[] {iface}, (p, m, a) -> {
                    switch (m.getName()) {
                        case "registerContentObserver":
                            // (Uri, boolean notifyForDescendants, IContentObserver, int user, ...)
                            register((Uri) a[0], (Boolean) a[1], (IContentObserver) a[2],
                                    (Integer) a[3]);
                            return null;
                        case "unregisterContentObserver":
                            unregister((IContentObserver) a[0]);
                            return null;
                        case "notifyChange":
                            // (Uri[], IContentObserver, boolean wantsSelf, int flags, int user, ...)
                            if (a.length >= 5 && a[0] instanceof Uri[]) {
                                dispatch((Uri[]) a[0], (IContentObserver) a[1], (Boolean) a[2],
                                        (Integer) a[3], (Integer) a[4]);
                            }
                            return null;
                        default:
                            if (AccountSync.handles(m.getName())) return AccountSync.call(m, a);
                            return HostBootstrap.defaultValue(m.getReturnType());
                    }
                });
    }

    static void register(Uri uri, boolean descendants, IContentObserver observer, int user) {
        if (uri == null || observer == null) return;
        final List<Runnable> run;
        synchronized (sEntries) {
            sEntries.add(new Entry(uri, descendants, observer, user));
            run = new ArrayList<>(sOnRegister);
        }
        for (Runnable r : run) r.run();
    }

    static void unregister(IContentObserver observer) {
        synchronized (sEntries) {
            sEntries.removeIf(e -> same(e.observer, observer));
        }
    }

    /** Run `r` now and each time an observer registers: for a4l's watchers that start lazily. */
    static void onRegister(Runnable r) {
        synchronized (sEntries) {
            sOnRegister.add(r);
        }
        r.run();
    }

    /** Whether an observer is registered that a change to `uri` would reach. */
    static boolean observed(Uri uri) {
        synchronized (sEntries) {
            for (Entry e : sEntries) {
                if (matches(e, uri)) return true;
            }
        }
        return false;
    }

    /** A change a4l makes itself (a setting), as the settings provider notifies on Android. */
    public static void notify(Uri uri) {
        dispatch(new Uri[] {uri}, null, false, 0, android.os.UserHandle.myUserId());
    }

    static void dispatch(Uri[] uris, IContentObserver from, boolean wantsSelf, int flags,
            int user) {
        final List<Entry> entries;
        synchronized (sEntries) {
            entries = new ArrayList<>(sEntries);
        }
        for (Entry e : entries) {
            final boolean self = from != null && same(e.observer, from);
            if (self && !wantsSelf) continue;
            final List<Uri> hit = new ArrayList<>();
            for (Uri u : uris) {
                if (u != null && matches(e, u)) hit.add(u);
            }
            if (hit.isEmpty()) continue;
            try {
                e.observer.onChangeEtc(self, hit.toArray(new Uri[0]), flags, user);
            } catch (Throwable t) {
                // One observer's failure is not another's: Android delivers each by itself.
                System.err.println("acl ContentObservers: an observer threw: " + t);
            }
        }
    }

    // A change reaches an observer of the same URI, of a URI under it, and of a URI above it
    // that asked for descendants.
    private static boolean matches(Entry e, Uri changed) {
        if (!eq(e.uri.getScheme(), changed.getScheme())
                || !eq(e.uri.getAuthority(), changed.getAuthority())) {
            return false;
        }
        final List<String> r = e.uri.getPathSegments(), c = changed.getPathSegments();
        final int n = Math.min(r.size(), c.size());
        for (int i = 0; i < n; i++) {
            if (!r.get(i).equals(c.get(i))) return false;
        }
        return r.size() <= c.size() ? (r.size() == c.size() || e.descendants) : true;
    }

    private static boolean eq(String a, String b) {
        return a == null ? b == null : a.equals(b);
    }

    private static boolean same(IContentObserver a, IContentObserver b) {
        if (a == b) return true;
        if (a == null || b == null) return false;
        final android.os.IBinder x = a.asBinder(), y = b.asBinder();
        return x != null && x == y;
    }
}
