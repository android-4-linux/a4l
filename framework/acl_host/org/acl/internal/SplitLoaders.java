// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code, from the documented behavior of android:isolatedSplits,
// uses-split and Context.createContextForSplit. No GPL-3.0 sources.
package org.acl.internal;

import android.content.Context;
import android.content.ContextWrapper;
import android.content.pm.PackageManager.NameNotFoundException;
import android.content.res.AssetManager;
import android.content.res.XmlResourceParser;
import java.util.HashMap;
import java.util.HashSet;
import java.util.Map;
import java.util.Set;

/**
 * The feature splits of an app that asks for them to be isolated ({@code isolatedSplits} on its
 * {@code <manifest>}). Each has its code in a class loader of its own. Its parent is the loader
 * of the split it names in {@code <uses-split>}, else the base APK's, which has none of their
 * code (src/shell/main.cpp). A component that a split declares is made from that split's loader,
 * with the split's context. An app may look at both: Chrome ends where its Activity's loader is
 * not its context's.
 *
 * <p>The resources are the app's in every context, the splits' among them.
 *
 * <p>For any other app there is one loader with everything, and each call here answers that.
 */
final class SplitLoaders {
    private static final String NS = "http://schemas.android.com/apk/res/android";

    private static final class Split {
        String name, path, uses;
        final Set<String> components = new HashSet<>();
        ClassLoader loader;
    }

    private static Map<String, Split> sSplits;  // by name; guarded by the class

    private SplitLoaders() {}

    /** Whether the app's splits are isolated, as `a4l run` read it from the base's manifest. */
    static boolean isolated() {
        return "1".equals(System.getenv("ACL_ISOLATED_SPLITS"));
    }

    private static synchronized Map<String, Split> splits(Context app) {
        if (sSplits != null) return sSplits;
        final Map<String, Split> found = new HashMap<>();
        final String[] names = HostBootstrap.splitNames(), paths = HostBootstrap.splitApkPaths();
        final AssetManager assets = app.getResources().getAssets();
        for (int i = 0; i < names.length && i < paths.length; i++) {
            if (MergedManifest.isConfigSplit(names[i])) continue;
            final Split s = new Split();
            s.name = names[i];
            s.path = paths[i];
            final int cookie = assets.findCookieForPath(s.path);
            try (XmlResourceParser xml = cookie > 0
                    ? assets.openXmlResourceParser(cookie, "AndroidManifest.xml") : null) {
                if (xml != null) read(xml, app.getPackageName(), s);
            } catch (Exception e) {
                android.util.Log.w("acl", "split " + s.name + ": manifest not read: " + e);
            }
            found.put(s.name, s);
        }
        return sSplits = found;
    }

    private static void read(XmlResourceParser xml, String pkg, Split s) throws Exception {
        for (int ev = xml.next(); ev != XmlResourceParser.END_DOCUMENT; ev = xml.next()) {
            if (ev != XmlResourceParser.START_TAG) continue;
            final String name = xml.getAttributeValue(NS, "name");
            if (name == null) continue;
            switch (xml.getName()) {
                case "uses-split":
                    s.uses = name;
                    break;
                case "activity":
                case "service":
                case "receiver":
                case "provider":
                    s.components.add(name.startsWith(".") ? pkg + name
                            : name.indexOf('.') < 0 ? pkg + "." + name : name);
                    break;
                default:
                    break;
            }
        }
    }

    private static synchronized ClassLoader loader(Context app, Split s, int depth) {
        if (s.loader != null) return s.loader;
        final Split uses = s.uses == null ? null : splits(app).get(s.uses);
        // A split that names itself, or one that names it, does not load.
        if (depth > splits(app).size())
            throw new IllegalStateException("split " + s.name + " depends on itself");
        final ClassLoader parent = uses != null ? loader(app, uses, depth + 1)
                : SplitLoaders.class.getClassLoader();
        s.loader = new dalvik.system.PathClassLoader(s.path,
                app.getApplicationInfo().nativeLibraryDir, parent);
        return s.loader;
    }

    private static Split declaring(Context app, String component) {
        if (!isolated() || component == null) return null;
        for (Split s : splits(app).values()) if (s.components.contains(component)) return s;
        return null;
    }

    /** The loader that {@code component} of the app {@code app} is made from. */
    static ClassLoader of(Context app, String component) {
        final Split s = declaring(app, component);
        return s == null ? app.getClassLoader() : loader(app, s, 0);
    }

    /** The context {@code component} gets: its split's, else {@code given}. */
    static Context context(Context app, String component, Context given) {
        final Split s = declaring(app, component);
        return s == null ? given : new SplitContext(app, loader(app, s, 0));
    }

    /** Context.createContextForSplit of an app with isolated splits. */
    static Context forSplit(Context app, String name) throws NameNotFoundException {
        final Split s = splits(app).get(name);
        if (s == null) {
            for (String n : HostBootstrap.splitNames()) if (n.equals(name)) return app;
            throw new NameNotFoundException(name);
        }
        return new SplitContext(app, loader(app, s, 0));
    }

    /** The app's context with a split's class loader. */
    private static final class SplitContext extends ContextWrapper {
        private final RootContext mRoot = new RootContext(this);
        private final Context mApp;
        private final ClassLoader mLoader;
        private android.view.LayoutInflater mInflater;
        private android.content.res.Resources.Theme mTheme;

        SplitContext(Context app, ClassLoader loader) {
            super(app);
            mApp = app;
            mLoader = loader;
        }

        // The end of the chain of wrappers, whose mClassLoader an app may set: see RootContext.
        @Override public Context getBaseContext() {
            return mRoot;
        }

        @Override public ClassLoader getClassLoader() {
            final ClassLoader own = mRoot.mClassLoader;
            return own != null ? own : mLoader;
        }

        // A layout's classes are looked for with the loader of the inflater's context.
        @Override public synchronized Object getSystemService(String name) {
            if (!LAYOUT_INFLATER_SERVICE.equals(name)) return super.getSystemService(name);
            if (mInflater == null)
                mInflater = ((android.view.LayoutInflater) super.getSystemService(name))
                        .cloneInContext(this);
            return mInflater;
        }

        @Override public synchronized android.content.res.Resources.Theme getTheme() {
            if (mTheme == null) {
                mTheme = getResources().newTheme();
                mTheme.setTo(super.getTheme());
            }
            return mTheme;
        }

        @Override public void setTheme(int resid) {
            getTheme().applyStyle(resid, true);
        }

        @Override public Context createContextForSplit(String name) throws NameNotFoundException {
            return forSplit(mApp, name);
        }
    }
}
