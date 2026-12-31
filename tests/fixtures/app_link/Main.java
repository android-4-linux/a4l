// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; public Android API only. No GPL-3.0 sources.
//
// An app that a web page returns to through an https address the app claims (an App Link).
// It opens the pages A4L_TEST_PAGES names in a browser tab, one after the other. Link is the
// Activity the manifest gives the addresses to; a page that has not come back to it after a
// few seconds stayed in the tab. The test's sites have a certificate of the test's own, which
// this app trusts for its connections (A4L_TEST_CERT).
//
// Logs "APPLINK:" lines and "APPLINK: done" at the end.
package com.acl.applink;

import android.app.Activity;
import android.content.Intent;
import android.graphics.Color;
import android.net.Uri;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.view.View;

import java.io.FileInputStream;
import java.security.KeyStore;
import java.security.cert.CertificateFactory;

import javax.net.ssl.HttpsURLConnection;
import javax.net.ssl.SSLContext;
import javax.net.ssl.TrustManagerFactory;

public class Main extends Activity {
    static final String[] PAGES = System.getenv("A4L_TEST_PAGES").split(" ");
    static final Handler sMain = new Handler(Looper.getMainLooper());
    static Main sSelf;
    static int sPage = -1;

    static void log(String s) {
        Log.i("acl", "APPLINK: " + s);
    }

    static final Runnable sStayed = new Runnable() {
        @Override public void run() {
            log("page " + sPage + " stayed in the tab");
            next();
        }
    };

    static void next() {
        sMain.removeCallbacks(sStayed);
        if (++sPage == PAGES.length) {
            log("done");
            System.exit(0);
        }
        final Bundle session = new Bundle();
        session.putBinder("android.support.customtabs.extra.SESSION", null);
        final Intent view = new Intent(Intent.ACTION_VIEW, Uri.parse(PAGES[sPage]));
        view.putExtras(session);
        sSelf.startActivity(view);
        sMain.postDelayed(sStayed, sPage == 0 ? 15000 : 5000);
    }

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        sSelf = this;
        final View v = new View(this);
        v.setBackgroundColor(Color.BLUE);
        setContentView(v);
        try (FileInputStream in = new FileInputStream(System.getenv("A4L_TEST_CERT"))) {
            final KeyStore ks = KeyStore.getInstance(KeyStore.getDefaultType());
            ks.load(null, null);
            ks.setCertificateEntry("test",
                    CertificateFactory.getInstance("X.509").generateCertificate(in));
            final TrustManagerFactory tm = TrustManagerFactory.getInstance(
                    TrustManagerFactory.getDefaultAlgorithm());
            tm.init(ks);
            final SSLContext tls = SSLContext.getInstance("TLS");
            tls.init(null, tm.getTrustManagers(), null);
            HttpsURLConnection.setDefaultSSLSocketFactory(tls.getSocketFactory());
        } catch (Exception e) {
            log("FAIL no trust: " + e);
            System.exit(3);
        }
        sMain.postDelayed(new Runnable() {
            @Override public void run() { next(); }
        }, 500);
    }

    /** Takes the app's own links. */
    public static class Link extends Activity {
        @Override protected void onCreate(Bundle b) {
            super.onCreate(b);
            final Intent in = getIntent();
            final Uri d = in.getData();
            log("page " + sPage + " came back: path=" + d.getPath() + " code="
                    + d.getQueryParameter("code") + " browsable="
                    + in.hasCategory(Intent.CATEGORY_BROWSABLE));
            startActivity(new Intent(this, Main.class).addFlags(
                    Intent.FLAG_ACTIVITY_CLEAR_TOP | Intent.FLAG_ACTIVITY_SINGLE_TOP));
            finish();
            sMain.postDelayed(new Runnable() {
                @Override public void run() { next(); }
            }, 500);
        }
    }
}
