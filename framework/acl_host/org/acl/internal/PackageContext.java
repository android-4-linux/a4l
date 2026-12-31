// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l; Context.createPackageContext as the Android SDK documents it, and
// what AOSP's ContextImpl and LoadedApk (Apache-2.0) do for another app's package. No GPL-3.0
// sources.
package org.acl.internal;

import android.content.Context;
import android.content.ContextWrapper;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageManager.NameNotFoundException;
import android.content.pm.SigningDetails;
import android.content.res.AssetManager;
import android.content.res.Configuration;
import android.content.res.Resources;
import android.util.Log;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.util.HashMap;
import java.util.Map;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;

/**
 * Another app's package, as a Context of the app that asked: its name, its resources, and with
 * CONTEXT_INCLUDE_CODE a class loader on its code. Google's client library takes Play services'
 * TLS provider from one.
 *
 * <p>The package is read from the APK the broker opened for its app, so nothing is needed of where
 * the other app's files are. Code runs in this app with this app's rights. It is loaded only
 * where the APK's signature holds, and is by the signers PackageManager gave for the package,
 * which is what the app went by when it chose to trust it.
 *
 * <p>Files, preferences and services are those of the app that asked: the other app's directories
 * are its own.
 */
final class PackageContext extends ContextWrapper {
    /** What is loaded of one package. Kept, with its APK open, for as long as the app runs. */
    private static final class Loaded {
        final BinderLink.Package pkg;  // null for the WebView's
        final String apk;  // the open APK, by descriptor; the WebView's by its path
        // Guarded by sLoaded.
        Resources resources;
        ClassLoader code;  // null until code was asked for
        String libs;       // where its native libraries are; null: where Loader puts them

        Loaded(BinderLink.Package pkg, String apk, Resources resources) {
            this.pkg = pkg;
            this.apk = apk;
            this.resources = resources;
        }
    }

    private static final Map<String, Loaded> sLoaded = new HashMap<>();

    /** Takes the package's native libraries out of its APK as they are asked for. */
    static final class Loader extends dalvik.system.PathClassLoader {
        private final String mApk;
        private final File mLibs;

        Loader(String apk, File libs) {
            super(apk, Context.class.getClassLoader());
            mApk = apk;
            mLibs = libs;
        }

        @Override public String findLibrary(String name) {
            if (name == null || name.indexOf('/') >= 0) return null;
            final String file = System.mapLibraryName(name);
            try (ZipFile zip = new ZipFile(mApk)) {
                final ZipEntry e = zip.getEntry("lib/" + android.os.Build.SUPPORTED_ABIS[0]
                        + "/" + file);
                return e == null ? null : extract(zip, e, file);
            } catch (IOException e) {
                Log.w("acl", "library " + name + " of another package: " + e);
                return null;
            }
        }

        // Written afresh in each run, and put in place in one step: another process of this
        // app may have the file mapped.
        private synchronized String extract(ZipFile zip, ZipEntry e, String name)
                throws IOException {
            final File to = new File(mLibs, name);
            if (mDone.contains(name)) return to.getPath();
            if (!mLibs.isDirectory() && !mLibs.mkdirs()) throw new IOException("no " + mLibs);
            final File part = File.createTempFile(name, ".part", mLibs);
            try {
                try (InputStream in = zip.getInputStream(e);
                        FileOutputStream out = new FileOutputStream(part)) {
                    android.os.FileUtils.copy(in, out);
                }
                if (!part.renameTo(to)) throw new IOException("cannot rename " + part);
            } finally {
                part.delete();
            }
            mDone.add(name);
            return to.getPath();
        }

        private final java.util.Set<String> mDone = new java.util.HashSet<>();
    }

    private final String mName;
    private final Loaded mLoaded;
    private final Resources mResources;
    private final ClassLoader mCode;
    private final ApplicationInfo mInfo;
    private Resources.Theme mTheme;

    private PackageContext(Context asking, String name, Loaded loaded, Resources resources,
            ClassLoader code, ApplicationInfo info) {
        super(asking);
        mName = name;
        mLoaded = loaded;
        mResources = resources;
        mCode = code;
        mInfo = info;
    }

    /**
     * The WebView's package, once its classes are loaded. Chromium asks for its own package's
     * code, and has to be given the classes it runs from, as on Android: a second loader would
     * have classes that are not the same, and no engine.
     */
    static void webViewLoaded(android.content.pm.PackageInfo pi, ClassLoader code) {
        final Loaded l = new Loaded(null, pi.applicationInfo.sourceDir, null);
        l.code = code;
        l.libs = pi.applicationInfo.nativeLibraryDir;
        synchronized (sLoaded) {
            sLoaded.put(pi.packageName, l);
        }
    }

    /**
     * {@code asking.createPackageContext(name, flags)} for a package that is not its own.
     *
     * @throws NameNotFoundException where no such package is installed
     * @throws SecurityException where its code was asked for and may not be loaded
     */
    static Context create(Context asking, String name, int flags) throws NameNotFoundException {
        final boolean code = (flags & Context.CONTEXT_INCLUDE_CODE) != 0;
        // Throws where there is none, and gives the signers the app is told of.
        final android.content.pm.PackageInfo known = asking.getPackageManager().getPackageInfo(
                name, android.content.pm.PackageManager.GET_SIGNING_CERTIFICATES);
        final ApplicationInfo info = new ApplicationInfo(known.applicationInfo);
        if (code && (flags & Context.CONTEXT_IGNORE_SECURITY) == 0
                && info.uid != android.os.Process.myUid())
            throw new SecurityException("Requesting code from " + name + " (with uid " + info.uid
                    + ") to be run in process " + android.app.Application.getProcessName()
                    + " (with uid " + android.os.Process.myUid() + ")");
        final File libs = new File(asking.getCodeCacheDir(), "packages/" + name);
        final Loaded l;
        final ClassLoader loader;
        final Resources resources;
        synchronized (sLoaded) {
            Loaded had = sLoaded.get(name);
            if (had == null) {
                had = open(name);
                sLoaded.put(name, had);
            }
            l = had;
            if (l.resources == null) l.resources = HostBootstrap.otherPackageResources(l.apk);
            if (l.resources == null)
                throw new NameNotFoundException(name + ": its resources cannot be read");
            resources = l.resources;
            if (code && l.code == null) {
                verify(name, l.apk, known.signingInfo);
                l.code = new Loader(l.apk, libs);
                Log.i("acl", "package " + name + ": its code is loaded in this app");
            }
            loader = code ? l.code : Context.class.getClassLoader();
        }
        info.sourceDir = info.publicSourceDir = l.apk;
        info.nativeLibraryDir = l.libs != null ? l.libs : libs.getPath();
        return new PackageContext(asking, name, l, resources, loader, info);
    }

    private static Loaded open(String name) throws NameNotFoundException {
        final BinderLink.Package p = BinderLink.findPackage(name);
        if (p == null || p.apkFd < 0) throw new NameNotFoundException(name);
        final String apk = "/proc/self/fd/" + p.apkFd;
        final Resources r = HostBootstrap.otherPackageResources(apk);
        if (r == null) {
            p.closeApk();
            throw new NameNotFoundException(name + ": its resources cannot be read");
        }
        return new Loaded(p, apk, r);
    }

    // The whole APK is read for this: PackageManager only read who says they signed it.
    private static void verify(String name, String apk, android.content.pm.SigningInfo known) {
        final long t0 = android.os.SystemClock.elapsedRealtime();
        final android.content.pm.parsing.result.ParseResult<SigningDetails> r =
                android.util.apk.ApkSignatureVerifier.verify(
                        android.content.pm.parsing.result.ParseTypeImpl
                                .forParsingWithoutPlatformCompat().reset(),
                        apk, SigningDetails.SignatureSchemeVersion.SIGNING_BLOCK_V2);
        if (r.isError())
            throw new SecurityException("code of " + name + " not loaded: " + r.getErrorMessage());
        final android.content.pm.Signature[] told =
                known == null ? null : known.getApkContentsSigners();
        if (told == null || told.length == 0
                || !android.content.pm.Signature.areExactMatch(told, r.getResult().getSignatures()))
            throw new SecurityException("code of " + name + " not loaded: its signers changed");
        Log.i("acl", "package " + name + ": signature verified in "
                + (android.os.SystemClock.elapsedRealtime() - t0) + " ms");
    }

    @Override public String getPackageName() {
        return mName;
    }

    @Override public ClassLoader getClassLoader() {
        return mCode;
    }

    @Override public Resources getResources() {
        return mResources;
    }

    @Override public AssetManager getAssets() {
        return mResources.getAssets();
    }

    @Override public synchronized Resources.Theme getTheme() {
        if (mTheme == null) {
            mTheme = mResources.newTheme();
            mTheme.applyStyle(mInfo.theme != 0 ? mInfo.theme
                    : android.R.style.Theme_DeviceDefault_Light_DarkActionBar, true);
        }
        return mTheme;
    }

    @Override public synchronized void setTheme(int resid) {
        mTheme = mResources.newTheme();
        mTheme.applyStyle(resid, true);
    }

    @Override public ApplicationInfo getApplicationInfo() {
        return mInfo;
    }

    @Override public String getPackageCodePath() {
        return mLoaded.apk;
    }

    @Override public String getPackageResourcePath() {
        return mLoaded.apk;
    }

    /** Null, as on Android: the other app's Application does not run here. */
    @Override public Context getApplicationContext() {
        return null;
    }

    @Override public Context createPackageContext(String name, int flags)
            throws NameNotFoundException {
        return mName.equals(name) ? create(getBaseContext(), name, flags)
                : super.createPackageContext(name, flags);
    }

    @Override public Context createConfigurationContext(Configuration override) {
        final Configuration c = new Configuration(mResources.getConfiguration());
        c.updateFrom(override);
        return new PackageContext(getBaseContext(), mName, mLoaded,
                new Resources(mResources.getAssets(), mResources.getDisplayMetrics(), c), mCode,
                mInfo);
    }

    @Override public Context createDeviceProtectedStorageContext() {
        return this;
    }

    @Override public Context createAttributionContext(String tag) {
        return this;
    }
}
