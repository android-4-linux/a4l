// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture for tests/integration/run_network_security_test.py.
// Compiled against AOSP android.jar stubs (Apache-2.0). No GPL-3.0 sources.
//
// Connects to the test's server, whose certificate a CA of the test's own signed. The app's
// networkSecurityConfig trusts that CA for "localhost" alone. Logs "NETSEC:" lines.
package com.acl.netsec;

import android.app.Activity;
import android.os.Bundle;
import android.security.NetworkSecurityPolicy;
import java.io.IOException;
import java.net.HttpURLConnection;
import java.net.URL;
import javax.net.ssl.SSLHandshakeException;

public class Main extends Activity {
    private static void log(String s) {
        System.out.println("NETSEC: " + s);
    }

    private static String get(String url) {
        try {
            final HttpURLConnection c = (HttpURLConnection) new URL(url).openConnection();
            c.setConnectTimeout(10000);
            c.setReadTimeout(10000);
            return String.valueOf(c.getResponseCode());
        } catch (SSLHandshakeException e) {
            return "not trusted";
        } catch (IOException e) {
            return e.toString();
        }
    }

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        final String port = System.getenv("NETSEC_PORT");
        new Thread(() -> {
            log("declared " + get("https://localhost:" + port + "/"));
            log("other " + get("https://127.0.0.1:" + port + "/"));
            final NetworkSecurityPolicy p = NetworkSecurityPolicy.getInstance();
            log("cleartext " + p.isCleartextTrafficPermitted("localhost") + " "
                    + p.isCleartextTrafficPermitted("example.com"));
            System.exit(0);
        }).start();
    }
}
