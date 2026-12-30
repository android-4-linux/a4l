// SPDX-License-Identifier: Apache-2.0
// Provenance: java.security.Provider contract (AOSP android.jar, interface only); the provider's
// name and what it serves from AOSP's AndroidKeyStoreBCWorkaroundProvider (Apache-2.0), named
// there and not copied. No GPL-3.0 sources.
package org.acl.internal;

import java.security.NoSuchAlgorithmException;
import java.security.Provider;
import java.util.HashMap;
import java.util.Locale;
import java.util.Map;

/**
 * "AndroidKeyStoreBCWorkaround": the provider Android's keystore has its ciphers, MACs and
 * signatures in, beside "AndroidKeyStore" for the keys. An app that wraps a key with an RSA key
 * of the store asks for it by name (flutter_secure_storage does), and with no such provider its
 * storage failed at every call.
 *
 * <p>The keys of {@link AclKeyStoreProvider} are ordinary JCA keys, so each request goes to the
 * first other provider that has the algorithm. This one is the last in the order and lists no
 * services, so a request that names no provider is answered as before.
 */
final class AclKeyStoreCryptoProvider extends Provider {
    static final String NAME = "AndroidKeyStoreBCWorkaround";

    // What Cipher reads of a service before it makes one.
    private static final String[] ATTRIBUTES = {
        "SupportedModes", "SupportedPaddings", "SupportedKeyClasses", "SupportedKeyFormats"
    };

    AclKeyStoreCryptoProvider() {
        super(NAME, 1.0, "acl AndroidKeyStore ciphers, MACs and signatures (the platform's)");
    }

    @Override public Service getService(String type, String algorithm) {
        if (type == null || algorithm == null || !served(type, algorithm)) return null;
        for (Provider p : java.security.Security.getProviders()) {
            if (p instanceof AclKeyStoreCryptoProvider || p instanceof AclKeyStoreProvider) {
                continue;
            }
            final Service s = p.getService(type, algorithm);
            if (s != null) return new Through(this, s);
        }
        return null;
    }

    // The kinds of key the store makes: AES, HMAC, RSA and EC.
    private static boolean served(String type, String algorithm) {
        final String a = algorithm.toUpperCase(Locale.ROOT);
        switch (type) {
            case "Cipher": return a.equals("AES") || a.startsWith("AES/")
                    || a.equals("RSA") || a.startsWith("RSA/");
            case "Mac": return a.startsWith("HMAC");
            case "Signature": return a.contains("RSA") || a.contains("ECDSA");
            default: return false;
        }
    }

    private static final class Through extends Service {
        private final Service to;

        Through(Provider own, Service to) {
            super(own, to.getType(), to.getAlgorithm(), to.getClassName(), null, attributes(to));
            this.to = to;
        }

        private static Map<String, String> attributes(Service s) {
            final Map<String, String> out = new HashMap<>();
            for (String name : ATTRIBUTES) {
                final String value = s.getAttribute(name);
                if (value != null) out.put(name, value);
            }
            return out;
        }

        @Override public Object newInstance(Object parameter) throws NoSuchAlgorithmException {
            return to.newInstance(parameter);
        }

        @Override public boolean supportsParameter(Object parameter) {
            return to.supportsParameter(parameter);
        }
    }
}
