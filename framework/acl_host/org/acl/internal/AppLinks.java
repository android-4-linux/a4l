// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l host layer; Android's public documentation of App Links and the
// Digital Asset Links format. No GPL-3.0 sources.
package org.acl.internal;

import android.content.Context;
import android.content.pm.PackageManager;
import android.content.pm.Signature;
import android.net.Uri;
import android.os.SystemClock;
import android.util.Log;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.HashMap;
import java.util.HashSet;
import java.util.Locale;
import java.util.Map;
import java.util.Set;

import javax.net.ssl.HttpsURLConnection;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

/**
 * Whether a site says that the app may take its https addresses (Android's App Links). The
 * site says so in /.well-known/assetlinks.json: the app's package, and the certificate the app
 * is signed with. Android asks when it installs an app; a4l asks when a page in a browser tab
 * goes to an address the app's manifest claims.
 */
final class AppLinks {
    private static final String TAG = "acl";
    private static final String RELATION = "delegate_permission/common.handle_all_urls";
    private static final int TIMEOUT_MS = 5000;     // to connect, and for each read
    private static final int LIMIT_MS = 10000;      // for the whole answer
    private static final int LIMIT_BYTES = 1 << 20;

    // What each site answered while this process runs. One that gave no answer is not in it.
    private static final Map<String, Boolean> sSites = new HashMap<String, Boolean>();

    private AppLinks() {}

    /** The site's answer, or null when it has not been asked. */
    static Boolean known(Uri address) {
        synchronized (sSites) {
            return sSites.get(site(address));
        }
    }

    /** Asks the site. Not for the main thread: it waits for the network. */
    static boolean ask(Context c, Uri address) {
        final String site = site(address);
        final boolean ours;
        try {
            ours = lists(fetch(site), c.getPackageName(), signers(c));
        } catch (IOException | JSONException | PackageManager.NameNotFoundException
                | RuntimeException e) {
            Log.w(TAG, "app link: no answer from " + site + " ("
                    + e.getClass().getSimpleName() + ")");
            return false;
        }
        synchronized (sSites) {
            sSites.put(site, ours);
        }
        Log.i(TAG, "app link: " + site + (ours ? " lists the app" : " does not list the app"));
        return ours;
    }

    private static String site(Uri address) {
        final int port = address.getPort();
        return "https://" + String.valueOf(address.getHost()).toLowerCase(Locale.ROOT)
                + (port >= 0 && port != 443 ? ":" + port : "");
    }

    private static String fetch(String site) throws IOException {
        final long end = SystemClock.elapsedRealtime() + LIMIT_MS;
        final HttpsURLConnection c = (HttpsURLConnection)
                new URL(site + "/.well-known/assetlinks.json").openConnection();
        try {
            c.setConnectTimeout(TIMEOUT_MS);
            c.setReadTimeout(TIMEOUT_MS);
            // The file has to be on the site itself: a redirect is not followed.
            c.setInstanceFollowRedirects(false);
            final int code = c.getResponseCode();
            if (code >= 500) throw new IOException("HTTP " + code);
            if (code != 200) return "[]";
            final ByteArrayOutputStream out = new ByteArrayOutputStream();
            final byte[] buf = new byte[8192];
            try (InputStream in = c.getInputStream()) {
                for (int n; (n = in.read(buf)) > 0; ) {
                    out.write(buf, 0, n);
                    if (out.size() > LIMIT_BYTES || SystemClock.elapsedRealtime() > end) {
                        throw new IOException("too much, or too slow");
                    }
                }
            }
            return new String(out.toByteArray(), StandardCharsets.UTF_8);
        } finally {
            c.disconnect();
        }
    }

    // One statement has to name the package and every certificate the app is signed with.
    static boolean lists(String json, String pkg, Set<String> signers) throws JSONException {
        if (signers.isEmpty()) return false;
        final JSONArray all = new JSONArray(json);
        for (int i = 0; i < all.length(); i++) {
            final JSONObject statement = all.optJSONObject(i);
            final JSONObject target = statement != null ? statement.optJSONObject("target") : null;
            if (target == null || !"android_app".equals(target.optString("namespace"))
                    || !pkg.equals(target.optString("package_name"))
                    || !strings(statement.opt("relation")).contains(RELATION)) {
                continue;
            }
            final Set<String> listed = new HashSet<String>();
            for (String s : strings(target.opt("sha256_cert_fingerprints"))) {
                listed.add(s.replace(":", "").toLowerCase(Locale.ROOT));
            }
            if (listed.containsAll(signers)) return true;
        }
        return false;
    }

    private static Set<String> strings(Object o) {
        final Set<String> out = new HashSet<String>();
        if (o instanceof String) out.add((String) o);
        if (o instanceof JSONArray) {
            final JSONArray a = (JSONArray) o;
            for (int i = 0; i < a.length(); i++) out.add(a.optString(i));
        }
        return out;
    }

    // SHA-256 of the app's signing certificates. None for an APK that is not signed.
    private static Set<String> signers(Context c) throws PackageManager.NameNotFoundException {
        final android.content.pm.SigningInfo info = c.getPackageManager().getPackageInfo(
                c.getPackageName(), PackageManager.GET_SIGNING_CERTIFICATES).signingInfo;
        final Signature[] certs = info != null ? info.getApkContentsSigners() : null;
        final Set<String> out = new HashSet<String>();
        if (certs == null) return out;
        try {
            for (Signature s : certs) {
                final StringBuilder hex = new StringBuilder();
                for (byte b : MessageDigest.getInstance("SHA-256").digest(s.toByteArray())) {
                    hex.append(String.format(Locale.ROOT, "%02x", b & 0xff));
                }
                out.add(hex.toString());
            }
        } catch (java.security.NoSuchAlgorithmException e) {
            throw new IllegalStateException(e);
        }
        return out;
    }
}
