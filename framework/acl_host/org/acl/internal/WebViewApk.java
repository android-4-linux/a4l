// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l; what a WebView package's manifest says follows AOSP's WebViewFactory.
package org.acl.internal;

import android.content.pm.ApplicationInfo;
import android.content.pm.PackageInfo;
import android.content.res.AssetFileDescriptor;
import android.content.res.AssetManager;
import android.content.res.XmlResourceParser;
import android.os.Bundle;

import java.io.File;
import java.io.IOException;

/** The WebView APK a4l was given, as an installed package: what its own manifest says. */
final class WebViewApk {
    private WebViewApk() {}

    private static final String NS = "http://schemas.android.com/apk/res/android";
    private static final String LIBRARY = "com.android.webview.WebViewLibrary";

    /**
     * The package in {@code apk}. {@code libDir} is where its engine was extracted, null before
     * it is. Throws where the file is not a WebView's: its manifest names no engine.
     */
    static PackageInfo read(String apk, File libDir) throws Exception {
        final PackageInfo pi = new PackageInfo();
        final ApplicationInfo ai = new ApplicationInfo();
        ai.metaData = new Bundle();
        final AssetManager am = new AssetManager();
        try {
            final int cookie = am.addAssetPath(apk);
            if (cookie == 0) throw new IOException("not an APK: " + apk);
            try (XmlResourceParser xml = am.openXmlResourceParser(cookie, "AndroidManifest.xml")) {
                for (int ev = xml.getEventType(); ev != XmlResourceParser.END_DOCUMENT;
                        ev = xml.next()) {
                    if (ev != XmlResourceParser.START_TAG) continue;
                    final String tag = xml.getName();
                    if ("manifest".equals(tag)) {
                        pi.packageName = xml.getAttributeValue(null, "package");
                        pi.versionName = xml.getAttributeValue(NS, "versionName");
                        final long low = xml.getAttributeIntValue(NS, "versionCode", 0);
                        final long high = xml.getAttributeIntValue(NS, "versionCodeMajor", 0);
                        pi.setLongVersionCode(high << 32 | low & 0xffffffffL);
                    } else if ("uses-sdk".equals(tag)) {
                        ai.minSdkVersion = xml.getAttributeIntValue(NS, "minSdkVersion", 1);
                        ai.targetSdkVersion = xml.getAttributeIntValue(NS, "targetSdkVersion",
                                ai.minSdkVersion);
                    } else if ("application".equals(tag)) {
                        // Chromium tells its kinds of WebView apart by this name.
                        ai.className = xml.getAttributeValue(NS, "name");
                    } else if ("meta-data".equals(tag)
                            && LIBRARY.equals(xml.getAttributeValue(NS, "name"))) {
                        ai.metaData.putString(LIBRARY, xml.getAttributeValue(NS, "value"));
                    }
                }
            }
        } finally {
            am.close();
        }
        if (pi.packageName == null || library(ai) == null)
            throw new IOException("not a WebView's APK: " + apk);
        ai.packageName = pi.packageName;
        ai.enabled = true;
        ai.flags = ApplicationInfo.FLAG_INSTALLED | ApplicationInfo.FLAG_HAS_CODE;
        ai.sourceDir = ai.publicSourceDir = apk;
        if (libDir != null) ai.nativeLibraryDir = libDir.getAbsolutePath();
        pi.applicationInfo = ai;
        pi.firstInstallTime = pi.lastUpdateTime = new File(apk).lastModified();
        return pi;
    }

    /** Whether the linker can map {@code entry} where it lies: stored, and on a page. */
    static boolean mappable(String apk, String entry) {
        final AssetManager am = new AssetManager();
        try (AssetFileDescriptor fd = am.openNonAssetFd(am.addAssetPath(apk), entry)) {
            return fd.getStartOffset() % 4096 == 0;
        } catch (IOException e) {
            return false;  // compressed
        } finally {
            am.close();
        }
    }

    /** The file name of the package's engine, a plain one; null where it names none. */
    static String library(ApplicationInfo ai) {
        final String so = ai.metaData.getString(LIBRARY);
        return so == null || so.isEmpty() || so.indexOf('/') >= 0 ? null : so;
    }
}
