// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code; the <permission> manifest element and
// PackageManager.getPermissionInfo as the Android SDK documents them; <protected-broadcast>
// as AOSP's core/res/AndroidManifest.xml uses it (Apache-2.0). No GPL-3.0 sources.
package org.acl.internal;

import android.content.pm.PermissionInfo;
import android.content.res.AssetManager;
import android.content.res.XmlResourceParser;

import java.util.HashMap;
import java.util.HashSet;
import java.util.Map;
import java.util.Set;

/**
 * The permissions declared with {@code <permission>}: the platform's, in framework-res's
 * manifest, and the app's own, read once. Each gives its name, package and protection level,
 * which is what PackageManager.getPermissionInfo answers.
 */
final class Permissions {
    private Permissions() {}

    private static final String NS = "http://schemas.android.com/apk/res/android";
    private static Map<String, PermissionInfo> sDeclared;

    private static Set<String> sProtected;

    /**
     * Whether {@code action} is a protected broadcast, one framework-res's manifest names with
     * {@code <protected-broadcast>}: on Android only the system may send it, so no app here may
     * send it to another (AppBroadcasts).
     */
    static boolean isProtectedBroadcast(String action) {
        return action != null && protectedBroadcasts().contains(action);
    }

    private static synchronized Set<String> protectedBroadcasts() {
        if (sProtected != null) return sProtected;
        final Set<String> out = new HashSet<>();
        final String framework = HostBootstrap.sFrameworkResPath;
        if (framework == null) return out;
        final AssetManager am = new AssetManager();
        try {
            if (am.addAssetPath(framework) != 0) {
                final XmlResourceParser xml = am.openXmlResourceParser("AndroidManifest.xml");
                try {
                    for (int ev = xml.getEventType(); ev != XmlResourceParser.END_DOCUMENT;
                            ev = xml.next()) {
                        if (ev == XmlResourceParser.START_TAG
                                && "protected-broadcast".equals(xml.getName())) {
                            final String name = xml.getAttributeValue(NS, "name");
                            if (name != null) out.add(name);
                        }
                    }
                } finally {
                    xml.close();
                }
            }
            sProtected = out;
        } catch (Throwable t) {
            android.util.Log.w("acl", "protected broadcasts not read: " + t);
        } finally {
            am.close();
        }
        return out;
    }

    /** A copy of the declaration of {@code name}, or null when nothing declares it. */
    static PermissionInfo info(String name) {
        if (name == null) return null;
        final PermissionInfo pi = declared().get(name);
        return pi != null ? new PermissionInfo(pi) : null;
    }

    private static synchronized Map<String, PermissionInfo> declared() {
        if (sDeclared != null) return sDeclared;
        final Map<String, PermissionInfo> out = new HashMap<>();
        final String framework = HostBootstrap.sFrameworkResPath;
        if (framework != null) {
            final AssetManager am = new AssetManager();
            try {
                if (am.addAssetPath(framework) != 0)
                    read(am.openXmlResourceParser("AndroidManifest.xml"), "android", out);
            } catch (Throwable t) {
                android.util.Log.w("acl", "platform permissions not read: " + t);
            } finally {
                am.close();
            }
        }
        final HostBootstrap.AppContext c = HostBootstrap.sAppContext;
        if (c != null) {
            try {
                read(HostBootstrap.openBaseManifest(c.getResources().getAssets(),
                        c.getApplicationInfo() != null ? c.getApplicationInfo().sourceDir
                                : null), c.getPackageName(), out);
            } catch (Throwable t) {
                android.util.Log.w("acl", "the app's permissions not read: " + t);
            }
        }
        // Kept only once the app's manifest could be read with them.
        if (c != null) sDeclared = out;
        return out;
    }

    private static void read(XmlResourceParser xml, String pkg, Map<String, PermissionInfo> out)
            throws Exception {
        try {
            for (int ev = xml.getEventType(); ev != XmlResourceParser.END_DOCUMENT;
                    ev = xml.next()) {
                if (ev != XmlResourceParser.START_TAG || !"permission".equals(xml.getName()))
                    continue;
                final String name = xml.getAttributeValue(NS, "name");
                if (name == null || out.containsKey(name)) continue;
                final PermissionInfo pi = new PermissionInfo();
                pi.name = name;
                pi.packageName = pkg;
                pi.protectionLevel = xml.getAttributeIntValue(NS, "protectionLevel",
                        PermissionInfo.PROTECTION_NORMAL);
                pi.group = xml.getAttributeValue(NS, "permissionGroup");
                out.put(name, pi);
            }
        } finally {
            xml.close();
        }
    }
}
