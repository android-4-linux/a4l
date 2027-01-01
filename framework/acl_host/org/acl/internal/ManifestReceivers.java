// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code; android.content.BroadcastReceiver, IntentFilter and
// AppComponentFactory.instantiateReceiver as the Android SDK documents them, and the rule
// from Android 8 that an implicit broadcast does not reach a receiver declared in the
// manifest. No GPL-3.0 sources.
package org.acl.internal;

import android.content.BroadcastReceiver;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.res.Resources;
import android.content.res.XmlResourceParser;
import android.os.Handler;
import android.os.Looper;

import java.util.ArrayList;
import java.util.List;

/**
 * The receivers the app declares in its manifest. a4l delivered broadcasts to receivers an app
 * registers with registerReceiver only; one declared with {@code <receiver>} was never made.
 * Here a broadcast the app sends reaches them too, as on Android: a new receiver object for
 * each broadcast, made through the app's AppComponentFactory, its onReceive run on the main
 * thread. Which receivers take it is decided as Android decides:
 *
 * <ul>
 * <li>a broadcast naming a component goes to that receiver alone;
 * <li>otherwise one of the receiver's intent filters has to match it (action, categories and
 *     data, by IntentFilter.match), and the receiver has to be enabled;
 * <li>a broadcast that names no package reaches none of them for an app that targets
 *     Android 8 or later, as Android holds back implicit broadcasts from manifest receivers;
 * <li>only the receivers of this process: where the app's processes run apart, each has its
 *     own (the broadcast reaches the others through HostBootstrap.forwardBroadcast).
 * </ul>
 *
 * Higher android:priority goes first. An ordered broadcast does not reach them yet.
 */
final class ManifestReceivers {
    private ManifestReceivers() {}

    private static final String TAG = "acl.broadcast";

    /** One {@code <receiver>}: its class and its intent filters. */
    static final class Declared {
        final String name;
        final List<IntentFilter> filters = new ArrayList<>();

        Declared(String name) {
            this.name = name;
        }
    }

    // Read from the manifest the first time a broadcast is sent.
    private static List<Declared> sDeclared;

    static synchronized List<Declared> declared() {
        if (sDeclared != null) return sDeclared;
        final List<Declared> out = new ArrayList<>();
        final Context c = HostBootstrap.sAppContext;
        if (c == null) return out;  // asked again once there is a context
        final String ns = "http://schemas.android.com/apk/res/android";
        final String pkg = c.getPackageName();
        final Resources res = c.getResources();
        XmlResourceParser xml = null;
        try {
            xml = HostBootstrap.openBaseManifest(res.getAssets(),
                    c.getApplicationInfo() != null ? c.getApplicationInfo().sourceDir : null);
            Declared current = null;
            IntentFilter filter = null;
            for (int ev = xml.getEventType(); ev != XmlResourceParser.END_DOCUMENT;
                    ev = xml.next()) {
                final String tag = xml.getName();
                if (ev == XmlResourceParser.END_TAG) {
                    if ("receiver".equals(tag)) current = null;
                    else if ("intent-filter".equals(tag)) filter = null;
                    continue;
                }
                if (ev != XmlResourceParser.START_TAG) continue;
                if ("receiver".equals(tag)) {
                    final String name = HostBootstrap.normalizeClass(
                            xml.getAttributeValue(ns, "name"), pkg);
                    current = name != null ? new Declared(name) : null;
                    if (current != null) out.add(current);
                } else if (current == null) {
                    continue;
                } else if ("intent-filter".equals(tag)) {
                    filter = new IntentFilter();
                    filter.setPriority(xml.getAttributeIntValue(ns, "priority", 0));
                    current.filters.add(filter);
                } else if (filter == null) {
                    continue;
                } else if ("action".equals(tag)) {
                    final String name = xml.getAttributeValue(ns, "name");
                    if (name != null) filter.addAction(name);
                } else if ("category".equals(tag)) {
                    final String name = xml.getAttributeValue(ns, "name");
                    if (name != null) filter.addCategory(name);
                } else if ("data".equals(tag)) {
                    addData(filter, xml, res, ns);
                }
            }
        } catch (Throwable t) {
            android.util.Log.w(TAG, "manifest receivers not read: " + t);
        } finally {
            if (xml != null) xml.close();
        }
        sDeclared = out;
        return out;
    }

    private static void addData(IntentFilter filter, XmlResourceParser xml, Resources res,
            String ns) {
        final String scheme = HostBootstrap.manifestString(xml, res, ns, "scheme");
        final String host = HostBootstrap.manifestString(xml, res, ns, "host");
        final String path = HostBootstrap.manifestString(xml, res, ns, "path");
        final String prefix = HostBootstrap.manifestString(xml, res, ns, "pathPrefix");
        final String pattern = HostBootstrap.manifestString(xml, res, ns, "pathPattern");
        final String type = HostBootstrap.manifestString(xml, res, ns, "mimeType");
        if (scheme != null) filter.addDataScheme(scheme);
        if (host != null)
            filter.addDataAuthority(host, HostBootstrap.manifestString(xml, res, ns, "port"));
        if (path != null) filter.addDataPath(path, android.os.PatternMatcher.PATTERN_LITERAL);
        if (prefix != null) filter.addDataPath(prefix, android.os.PatternMatcher.PATTERN_PREFIX);
        if (pattern != null)
            filter.addDataPath(pattern, android.os.PatternMatcher.PATTERN_SIMPLE_GLOB);
        if (type != null) {
            try {
                filter.addDataType(type);
            } catch (IntentFilter.MalformedMimeTypeException e) {
                // The filter is kept without the type.
            }
        }
    }

    /** The classes of the receivers here that take {@code intent}, highest priority first. */
    static List<String> receiversFor(Intent intent) {
        return receiversFor(intent, new ArrayList<Integer>());
    }

    /** As receiversFor, with each one's priority put in {@code priorities}, in the same order. */
    static List<String> receiversFor(Intent intent, List<Integer> priorities) {
        final List<String> out = new ArrayList<>();
        final Context c = HostBootstrap.sAppContext;
        if (c == null || intent == null) return out;
        final String pkg = c.getPackageName();
        final ComponentName cn = intent.getComponent();
        if (cn == null) {
            final String target = intent.getPackage();
            if (target != null && !target.equals(pkg)) return out;
            if (target == null && c.getApplicationInfo() != null
                    && c.getApplicationInfo().targetSdkVersion
                            >= android.os.Build.VERSION_CODES.O) {
                return out;
            }
        } else if (!pkg.equals(cn.getPackageName())) {
            return out;
        }
        priorities.clear();
        for (Declared d : declared()) {
            if (!enabled(d.name) || HostBootstrap.otherProcess(d.name, pkg) != null) continue;
            int best = Integer.MIN_VALUE;
            if (cn != null) {
                if (!cn.getClassName().equals(d.name)) continue;
                best = 0;
            } else {
                for (IntentFilter f : d.filters) {
                    if (f.match(c.getContentResolver(), intent, false, TAG) >= 0)
                        best = Math.max(best, f.getPriority());
                }
                if (best == Integer.MIN_VALUE) continue;
            }
            // Stable: equal priorities keep the manifest's order.
            int at = out.size();
            while (at > 0 && priorities.get(at - 1) < best) at--;
            out.add(at, d.name);
            priorities.add(at, best);
        }
        return out;
    }

    /** The filter of receiver {@code name} that takes {@code action}, or null. */
    static IntentFilter filterFor(String name, String action) {
        for (Declared d : declared()) {
            if (!d.name.equals(name)) continue;
            for (IntentFilter f : d.filters) if (f.hasAction(action)) return f;
        }
        return null;
    }

    private static boolean enabled(String name) {
        final HostBootstrap.Declared d = HostBootstrap.sDeclared.get(name);
        return d == null || d.enabled();
    }

    /**
     * Runs the receivers here that take {@code intent}, each on the main thread after the
     * send has returned, as Android delivers a broadcast. Returns how many there were.
     */
    static int deliver(final Intent intent) { return deliver(intent, 0); }

    /** The same, with the result code that a PendingIntent was sent with. */
    static int deliver(final Intent intent, final int code) {
        final List<String> names = receiversFor(intent);
        if (names.isEmpty()) return 0;
        android.util.Log.i(TAG, "deliver " + intent.getAction() + " -> " + names.size()
                + " manifest receiver(s)");
        final Handler main = new Handler(Looper.getMainLooper());
        for (final String name : names) main.post(() -> receive(name, intent, code));
        return names.size();
    }

    /**
     * As Android tells each app once it has booted: the first time the app runs in a boot of
     * the host, LOCKED_BOOT_COMPLETED and then BOOT_COMPLETED go to it, if it asks for
     * RECEIVE_BOOT_COMPLETED. The host's boot is told apart by the kernel's boot id, kept in
     * the app's data directory. Sent by the app's main process only, to the app itself (named
     * as its package, as these two reach manifest receivers on Android).
     */
    static void bootCompletedOnce() {
        final Context c = HostBootstrap.sAppContext;
        if (c == null) return;
        final String pkg = c.getPackageName();
        if (!pkg.equals(HostBootstrap.processName(pkg))) return;
        boolean asks = false;
        for (String p : HostBootstrap.AppPackageManager.requestedPermissions())
            asks |= android.Manifest.permission.RECEIVE_BOOT_COMPLETED.equals(p);
        if (!asks) return;
        final String boot;
        try {
            boot = new String(java.nio.file.Files.readAllBytes(
                    java.nio.file.Paths.get("/proc/sys/kernel/random/boot_id"))).trim();
        } catch (java.io.IOException | RuntimeException e) {
            return;  // no boot id: not told, rather than told on every run
        }
        final java.io.File mark = new java.io.File(c.getDataDir(), ".a4l-boot-id");
        try {
            if (mark.isFile() && boot.equals(new String(
                    java.nio.file.Files.readAllBytes(mark.toPath())).trim())) {
                return;
            }
            java.nio.file.Files.write(mark.toPath(), boot.getBytes());
        } catch (java.io.IOException | RuntimeException e) {
            android.util.Log.w(TAG, "boot not recorded (" + e + "); not telling the app of it");
            return;
        }
        android.util.Log.i(TAG, "first run in this boot: sending the boot broadcasts");
        c.sendBroadcast(new Intent(Intent.ACTION_LOCKED_BOOT_COMPLETED).setPackage(pkg));
        c.sendBroadcast(new Intent(Intent.ACTION_BOOT_COMPLETED).setPackage(pkg));
    }

    private static void receive(String name, Intent intent, int code) {
        // Not ordered: goAsync's finish has nothing to answer.
        run(name, intent, new BroadcastReceiver.PendingResult(code, null, null,
                BroadcastReceiver.PendingResult.TYPE_UNREGISTERED, false, false, null, 0,
                intent.getFlags()));
    }

    /**
     * Makes receiver {@code name} and runs its onReceive here with {@code pr}. Whether the
     * receiver took the result with goAsync (it then finishes it itself), or null when it
     * could not be made.
     */
    static Boolean run(String name, Intent intent, BroadcastReceiver.PendingResult pr) {
        final Context base = HostBootstrap.sAppContext;
        if (base == null) return null;
        final Context ctx = SplitLoaders.context(base, name,
                HostBootstrap.sApplication != null ? HostBootstrap.sApplication : base);
        final Intent sent = new Intent(intent);
        final ClassLoader cl = SplitLoaders.of(base, name);
        sent.setExtrasClassLoader(cl);
        BroadcastReceiver r;
        try {
            final android.app.AppComponentFactory f = HostBootstrap.componentFactory(base);
            r = f != null ? f.instantiateReceiver(cl, name, sent)
                    : (BroadcastReceiver) cl.loadClass(name).getDeclaredConstructor()
                            .newInstance();
        } catch (Throwable t) {
            android.util.Log.e(TAG, "cannot make receiver " + name, t);
            return null;
        }
        r.setPendingResult(pr);
        try {
            r.onReceive(ctx, sent);
        } catch (Throwable t) {
            android.util.Log.e(TAG, name + ".onReceive threw", t);
        }
        // goAsync hands the result to the receiver and clears it here.
        return r.getPendingResult() == null;
    }
}
