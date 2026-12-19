// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l; what is merged follows AOSP's ParsingPackageUtils.parseSplitApplication
// (Apache-2.0). No GPL-3.0 sources.
package org.acl.internal;

import android.content.res.AssetManager;
import android.content.res.XmlResourceParser;
import java.io.IOException;
import java.lang.reflect.InvocationHandler;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.lang.reflect.Proxy;
import java.util.ArrayList;
import java.util.List;
import org.xmlpull.v1.XmlPullParserException;

/**
 * The manifest of an app installed as a base APK and feature splits, read as one: the base's,
 * with what each split has in its {@code <application>} after the base's own entries there.
 *
 * <p>An app bundle's module declares its Activities, Services, Receivers and Providers in its
 * own APK (Chrome's are nearly all in split_chrome.apk), and Android adds them to the app's.
 * The split's attributes on {@code <manifest>} and {@code <application>}, and what it has
 * outside {@code <application>}, are not the app's, so a reader does not see them.
 */
final class MergedManifest implements InvocationHandler {
    private static final String MANIFEST = "AndroidManifest.xml";

    private final AssetManager assets;
    private final XmlResourceParser base;
    private final List<Integer> splits;  // cookies of the splits not read yet
    private XmlResourceParser current;

    private MergedManifest(AssetManager assets, XmlResourceParser base, List<Integer> splits) {
        this.assets = assets;
        this.base = base;
        this.splits = splits;
        this.current = base;
    }

    /** {@code base}, or where {@code assets} has feature splits of the app, the merged one. */
    static XmlResourceParser of(AssetManager assets, XmlResourceParser base) {
        final String[] paths = HostBootstrap.splitApkPaths();
        final String[] names = HostBootstrap.splitNames();
        final List<Integer> cookies = new ArrayList<>();
        for (int i = 0; i < paths.length && i < names.length; i++) {
            if (isConfigSplit(names[i])) continue;
            final int cookie = assets.findCookieForPath(paths[i]);
            if (cookie > 0) cookies.add(cookie);
        }
        if (cookies.isEmpty()) return base;
        return (XmlResourceParser) Proxy.newProxyInstance(MergedManifest.class.getClassLoader(),
                new Class<?>[] {XmlResourceParser.class},
                new MergedManifest(assets, base, cookies));
    }

    /** Whether a split only has resources or libraries for one configuration ("config.en",
     * "chrome.config.xhdpi"): it declares no components. */
    static boolean isConfigSplit(String name) {
        return name.startsWith("config.") || name.contains(".config.");
    }

    @Override public Object invoke(Object proxy, Method method, Object[] args) throws Throwable {
        switch (method.getName()) {
            case "next":
            case "nextToken":
                return next();
            case "nextTag": {
                int ev = next();
                if (ev == XmlResourceParser.TEXT && current.isWhitespace()) ev = next();
                if (ev != XmlResourceParser.START_TAG && ev != XmlResourceParser.END_TAG)
                    throw new XmlPullParserException("expected start or end tag", current, null);
                return ev;
            }
            case "close":
                if (current != base) current.close();
                base.close();
                return null;
            case "equals":
                return proxy == args[0];
            case "hashCode":
                return System.identityHashCode(proxy);
            default:
                try {
                    return method.invoke(current, args);
                } catch (InvocationTargetException e) {
                    throw e.getCause();
                }
        }
    }

    private int next() throws XmlPullParserException, IOException {
        for (;;) {
            final int ev = current.next();
            final boolean end = ev == XmlResourceParser.END_DOCUMENT
                    || (ev == XmlResourceParser.END_TAG && "application".equals(current.getName()));
            if (!end) return ev;
            if (current != base) current.close();
            else if (ev == XmlResourceParser.END_DOCUMENT) return ev;
            // The end of an <application>, the base's or a split's: the next split's entries,
            // and after the last one the end of the base's, where its parser still is.
            if (!openSplit()) {
                current = base;
                return XmlResourceParser.END_TAG;
            }
        }
    }

    // Goes to the first entry in the <application> of the next split that has one.
    private boolean openSplit() throws XmlPullParserException, IOException {
        while (!splits.isEmpty()) {
            final XmlResourceParser p = assets.openXmlResourceParser(splits.remove(0), MANIFEST);
            for (int ev = p.next(); ev != XmlResourceParser.END_DOCUMENT; ev = p.next()) {
                if (ev == XmlResourceParser.START_TAG && "application".equals(p.getName())) {
                    current = p;
                    return true;
                }
            }
            p.close();
        }
        return false;
    }
}
