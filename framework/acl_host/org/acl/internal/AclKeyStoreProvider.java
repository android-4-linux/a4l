// SPDX-License-Identifier: Apache-2.0
// Provenance: java.security.Provider/KeyStoreSpi/KeyGeneratorSpi SPI contracts (OpenJDK/AOSP
// android.jar, Apache-2.0/GPL-CE — interface only); AndroidKeyStore behavior from AOSP
// android.security.keystore docs. Key material persisted via [[KeystoreBridge]] -> svc/keystore.
// No GPL-3.0 sources.
package org.acl.internal;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.security.Key;
import java.security.KeyFactory;
import java.security.KeyPair;
import java.security.KeyPairGenerator;
import java.security.KeyPairGeneratorSpi;
import java.security.KeyStore;
import java.security.KeyStoreSpi;
import java.security.KeyStoreException;
import java.security.NoSuchAlgorithmException;
import java.security.PrivateKey;
import java.security.Provider;
import java.security.PublicKey;
import java.security.SecureRandom;
import java.security.Signature;
import java.security.UnrecoverableKeyException;
import java.security.cert.Certificate;
import java.security.cert.CertificateFactory;
import java.security.cert.X509Certificate;
import java.security.spec.AlgorithmParameterSpec;
import java.security.spec.PKCS8EncodedKeySpec;
import java.util.Collections;
import java.util.Date;
import java.util.Enumeration;

import javax.crypto.KeyGenerator;
import javax.crypto.KeyGeneratorSpi;
import javax.crypto.SecretKey;
import javax.crypto.spec.SecretKeySpec;

/**
 * a4l's stand-in for the Android Keystore JCE provider. A device backs "AndroidKeyStore" with
 * secure hardware (keystore2/Keymaster) and non-exportable keys; a4l has no such hardware, so this
 * provider generates REAL keys with the default JCA provider (conscrypt) and persists the key
 * MATERIAL via {@link KeystoreBridge} into the login keyring (svc/keystore -> Secret Service).
 *
 * <p>Honest limits: the material is readable in-process (a security downgrade from hardware), and
 * key ATTESTATION is impossible. setUserAuthenticationRequired is accepted and ignored — the
 * keyring unlock is the effective at-rest gate. This exists so apps that use AndroidKeyStore for
 * local key wrapping (Telegram's passcode, many others) run, not to reproduce hardware guarantees.
 *
 * <p>Scope so far: symmetric keys (KeyGenerator AES / HmacSHA*). Asymmetric (KeyPairGenerator +
 * self-signed cert) is a follow-up. Keys are held as ordinary JCA keys, so Cipher/Mac from the
 * default provider use them directly.
 */
public final class AclKeyStoreProvider extends Provider {
    private static final String TAG = "acl.keystore";

    public AclKeyStoreProvider() {
        super("AndroidKeyStore", 1.0, "acl AndroidKeyStore (Secret Service-backed, no hardware)");
        put("KeyStore.AndroidKeyStore", Spi.class.getName());
        // Symmetric key generation under the AndroidKeyStore provider name. JCA instantiates the SPI
        // no-arg and never tells it the requested algorithm, so each algorithm needs its own subclass.
        put("KeyGenerator.AES", AesKeyGenSpi.class.getName());
        put("KeyGenerator.HmacSHA1", HmacSha1KeyGenSpi.class.getName());
        put("KeyGenerator.HmacSHA256", HmacSha256KeyGenSpi.class.getName());
        put("KeyGenerator.HmacSHA384", HmacSha384KeyGenSpi.class.getName());
        put("KeyGenerator.HmacSHA512", HmacSha512KeyGenSpi.class.getName());
        // Asymmetric key generation. The private key + a self-signed cert are persisted; getKey
        // returns the private key (Signature/KeyAgreement use it), getCertificate the public cert.
        put("KeyPairGenerator.EC", EcKeyPairGenSpi.class.getName());
        put("KeyPairGenerator.RSA", RsaKeyPairGenSpi.class.getName());
        // What a key is: KeyFactory.getKeySpec(key, KeyInfo.class), as Android answers it.
        // Microsoft's sign-in library asks it of its RSA key for the encryption paddings the
        // key allows, before it wraps its token cache's key; with no KeyFactory.RSA here it
        // failed ("no such algorithm: RSA for provider AndroidKeyStore"), and the token cache
        // was not kept from one run to the next.
        put("KeyFactory.RSA", RsaKeyFactorySpi.class.getName());
        put("KeyFactory.EC", EcKeyFactorySpi.class.getName());
    }

    // The provider that makes the keys this one stores: the first that has the algorithm and
    // is not this one. getInstance(algorithm) alone takes the first provider in the app's
    // order, and where that is this provider (an app that asks by algorithm with no provider
    // name, or that moved the others) the generator called itself until the stack ran out.
    static Provider implementer(String type, String algorithm) throws NoSuchAlgorithmException {
        final Provider[] all = java.security.Security.getProviders(type + "." + algorithm);
        if (all != null) {
            for (Provider p : all) {
                if (!(p instanceof AclKeyStoreProvider)) return p;
            }
        }
        throw new NoSuchAlgorithmException(type + " " + algorithm);
    }

    /** Register the provider once, before any app touches KeyStore.getInstance("AndroidKeyStore"). */
    public static void install() {
        try {
            if (java.security.Security.getProvider("AndroidKeyStore") == null) {
                java.security.Security.addProvider(new AclKeyStoreProvider());
                android.util.Log.i(TAG, "AndroidKeyStore provider installed (Secret Service-backed)");
            }
            if (java.security.Security.getProvider(AclKeyStoreCryptoProvider.NAME) == null) {
                java.security.Security.addProvider(new AclKeyStoreCryptoProvider());
            }
        } catch (Throwable t) {
            android.util.Log.w(TAG, "AndroidKeyStore provider install failed: " + t);
        }
    }

    // The app's package = the keystore namespace (a4l runs one app per process).
    static String appPkg() {
        try {
            java.lang.reflect.Field f = HostBootstrap.class.getDeclaredField("sAppContext");
            f.setAccessible(true);
            Object ctx = f.get(null);
            if (ctx != null) return ((android.content.Context) ctx).getPackageName();
        } catch (Throwable ignored) {}
        return "org.acl.app";
    }

    // Blob format v1: [byte ver=1][byte kind=1 secret][UTF algo][int len][key bytes].
    static byte[] serializeSecret(SecretKey key) {
        try {
            ByteArrayOutputStream bos = new ByteArrayOutputStream();
            DataOutputStream out = new DataOutputStream(bos);
            out.writeByte(1);
            out.writeByte(1);  // secret
            out.writeUTF(key.getAlgorithm());
            byte[] enc = key.getEncoded();
            out.writeInt(enc.length);
            out.write(enc);
            out.flush();
            return bos.toByteArray();
        } catch (Exception e) {
            return null;
        }
    }
    // Blob format v1 kind=2 (keypair): [byte 1][byte 2][UTF keyAlgo][int][PKCS8 private][int][cert DER].
    static byte[] serializeKeyPair(String keyAlgo, PrivateKey priv, X509Certificate cert) {
        try {
            ByteArrayOutputStream bos = new ByteArrayOutputStream();
            DataOutputStream out = new DataOutputStream(bos);
            out.writeByte(1);
            out.writeByte(2);  // keypair
            out.writeUTF(keyAlgo);
            byte[] pkcs8 = priv.getEncoded();
            out.writeInt(pkcs8.length);
            out.write(pkcs8);
            byte[] der = cert.getEncoded();
            out.writeInt(der.length);
            out.write(der);
            out.flush();
            return bos.toByteArray();
        } catch (Exception e) {
            return null;
        }
    }

    // A deserialized entry: a SecretKey, or a (PrivateKey + self-signed cert) pair.
    static final class Entry {
        Key key;                 // SecretKey (kind 1) or PrivateKey (kind 2)
        X509Certificate cert;    // null for a secret key
    }
    static Entry deserialize(byte[] blob) {
        try {
            DataInputStream in = new DataInputStream(new ByteArrayInputStream(blob));
            int ver = in.readByte();
            int kind = in.readByte();
            if (ver != 1) return null;
            String algo = in.readUTF();
            Entry e = new Entry();
            if (kind == 1) {
                byte[] enc = new byte[in.readInt()];
                in.readFully(enc);
                e.key = new SecretKeySpec(enc, algo);
                return e;
            }
            if (kind == 2) {
                byte[] pkcs8 = new byte[in.readInt()];
                in.readFully(pkcs8);
                e.key = KeyFactory.getInstance(algo).generatePrivate(new PKCS8EncodedKeySpec(pkcs8));
                byte[] der = new byte[in.readInt()];
                in.readFully(der);
                e.cert = (X509Certificate) CertificateFactory.getInstance("X.509")
                        .generateCertificate(new ByteArrayInputStream(der));
                return e;
            }
            return null;
        } catch (Exception e) {
            return null;
        }
    }

    // --- KeyStore.AndroidKeyStore -------------------------------------------------------------
    public static final class Spi extends KeyStoreSpi {
        @Override public void engineLoad(InputStream stream, char[] password) { /* load(null) */ }
        @Override public void engineLoad(KeyStore.LoadStoreParameter param) { }
        @Override public void engineStore(OutputStream stream, char[] password) { }

        @Override public boolean engineContainsAlias(String alias) {
            return KeystoreBridge.contains(appPkg(), alias);
        }
        @Override public boolean engineIsKeyEntry(String alias) { return engineContainsAlias(alias); }
        @Override public boolean engineIsCertificateEntry(String alias) { return false; }

        @Override public Key engineGetKey(String alias, char[] password)
                throws UnrecoverableKeyException {
            byte[] blob = KeystoreBridge.load(appPkg(), alias);
            if (blob == null) return null;
            Entry e = deserialize(blob);
            if (e == null || e.key == null)
                throw new UnrecoverableKeyException("acl keystore: corrupt entry " + alias);
            return e.key;
        }
        @Override public Certificate engineGetCertificate(String alias) {
            byte[] blob = KeystoreBridge.load(appPkg(), alias);
            if (blob == null) return null;
            Entry e = deserialize(blob);
            return e != null ? e.cert : null;  // null for a symmetric entry
        }
        @Override public Certificate[] engineGetCertificateChain(String alias) {
            Certificate c = engineGetCertificate(alias);
            return c != null ? new Certificate[]{c} : null;
        }
        @Override public String engineGetCertificateAlias(Certificate cert) { return null; }
        @Override public Date engineGetCreationDate(String alias) {
            return engineContainsAlias(alias) ? new Date(0) : null;
        }

        @Override public void engineSetKeyEntry(String alias, Key key, char[] password,
                                                Certificate[] chain) throws KeyStoreException {
            byte[] blob = null;
            if (key instanceof SecretKey) {
                blob = serializeSecret((SecretKey) key);
            } else if (key instanceof PrivateKey && chain != null && chain.length > 0
                    && chain[0] instanceof X509Certificate) {
                blob = serializeKeyPair(key.getAlgorithm(), (PrivateKey) key, (X509Certificate) chain[0]);
            } else {
                throw new KeyStoreException("acl keystore: unsupported key entry for " + alias);
            }
            if (blob == null || !KeystoreBridge.store(appPkg(), alias, blob)) {
                throw new KeyStoreException("acl keystore: could not persist " + alias);
            }
        }
        @Override public void engineSetKeyEntry(String alias, byte[] key, Certificate[] chain)
                throws KeyStoreException {
            throw new KeyStoreException("acl keystore: raw key entries not supported");
        }
        @Override public void engineSetCertificateEntry(String alias, Certificate cert)
                throws KeyStoreException {
            throw new KeyStoreException("acl keystore: certificate entries not supported");
        }
        @Override public void engineDeleteEntry(String alias) {
            KeystoreBridge.erase(appPkg(), alias);
        }
        @Override public Enumeration<String> engineAliases() {
            return Collections.enumeration(java.util.Arrays.asList(KeystoreBridge.aliases(appPkg())));
        }
        @Override public int engineSize() { return KeystoreBridge.aliases(appPkg()).length; }
    }

    // --- KeyGenerator.{AES,HmacSHA*} under provider "AndroidKeyStore" -------------------------
    // Accepts a KeyGenParameterSpec (its keystoreAlias/keySize read reflectively so this compiles
    // without a hard dependency on android.security.keystore), generates a real key with the default
    // provider, persists it under the alias, and returns it. One public subclass per algorithm
    // because JCA instantiates the SPI no-arg and doesn't pass the requested algorithm name.
    public static final class AesKeyGenSpi extends KeyGenSpi { public AesKeyGenSpi() { setAlgorithm("AES"); } }
    public static final class HmacSha1KeyGenSpi extends KeyGenSpi { public HmacSha1KeyGenSpi() { setAlgorithm("HmacSHA1"); } }
    public static final class HmacSha256KeyGenSpi extends KeyGenSpi { public HmacSha256KeyGenSpi() { setAlgorithm("HmacSHA256"); } }
    public static final class HmacSha384KeyGenSpi extends KeyGenSpi { public HmacSha384KeyGenSpi() { setAlgorithm("HmacSHA384"); } }
    public static final class HmacSha512KeyGenSpi extends KeyGenSpi { public HmacSha512KeyGenSpi() { setAlgorithm("HmacSHA512"); } }

    public static class KeyGenSpi extends KeyGeneratorSpi {
        private String algorithm = "AES";
        private String alias;
        private int keySize = -1;
        private SecureRandom random;

        @Override protected void engineInit(SecureRandom random) {
            this.random = random;  // no alias -> generateKey() will fail like AndroidKeyStore does
        }
        @Override protected void engineInit(int keysize, SecureRandom random) {
            this.keySize = keysize; this.random = random;
        }
        @Override protected void engineInit(AlgorithmParameterSpec params, SecureRandom random) {
            this.random = random;
            if (params == null) return;
            try {
                Object a = params.getClass().getMethod("getKeystoreAlias").invoke(params);
                if (a != null) alias = a.toString();
            } catch (Throwable ignored) {}
            try {
                Object ks = params.getClass().getMethod("getKeySize").invoke(params);
                if (ks instanceof Integer && (Integer) ks > 0) keySize = (Integer) ks;
            } catch (Throwable ignored) {}
            // The purposes/auth/block-mode constraints (setUserAuthenticationRequired etc.) are
            // accepted and dropped: a4l has no per-key policy engine; the keyring unlock is the gate.
        }

        void setAlgorithm(String a) { algorithm = a; }

        @Override protected SecretKey engineGenerateKey() {
            try {
                KeyGenerator kg = KeyGenerator.getInstance(algorithm,
                        implementer("KeyGenerator", algorithm));
                if (keySize > 0) {
                    if (random != null) kg.init(keySize, random); else kg.init(keySize);
                } else if (random != null) {
                    kg.init(random);
                }
                SecretKey key = kg.generateKey();
                if (alias != null) {
                    byte[] blob = serializeSecret(key);
                    if (blob != null) KeystoreBridge.store(appPkg(), alias, blob);
                }
                return key;
            } catch (NoSuchAlgorithmException e) {
                throw new IllegalStateException("acl keystore: no KeyGenerator for " + algorithm, e);
            }
        }
    }

    // --- KeyFactory.{EC,RSA} under provider "AndroidKeyStore" ---------------------------------
    // getKeySpec(key, KeyInfo.class) describes a key of this store: made here, in software, of
    // its size, and usable for every purpose, padding and digest, since a4l keeps it as an
    // ordinary JCA key that the platform's Cipher and Signature take whatever they are asked
    // to do. Every other spec, and generatePublic/generatePrivate, is the platform's.
    public static final class RsaKeyFactorySpi extends KeyFactorySpiBase {
        public RsaKeyFactorySpi() { super("RSA"); }
    }
    public static final class EcKeyFactorySpi extends KeyFactorySpiBase {
        public EcKeyFactorySpi() { super("EC"); }
    }

    public static class KeyFactorySpiBase extends java.security.KeyFactorySpi {
        private final String keyAlgo;

        KeyFactorySpiBase(String keyAlgo) { this.keyAlgo = keyAlgo; }

        private KeyFactory platform() throws java.security.GeneralSecurityException {
            return KeyFactory.getInstance(keyAlgo, implementer("KeyFactory", keyAlgo));
        }

        @Override protected PublicKey engineGeneratePublic(java.security.spec.KeySpec spec)
                throws java.security.spec.InvalidKeySpecException {
            try {
                return platform().generatePublic(spec);
            } catch (java.security.spec.InvalidKeySpecException e) {
                throw e;
            } catch (java.security.GeneralSecurityException e) {
                throw new java.security.spec.InvalidKeySpecException(e);
            }
        }

        @Override protected PrivateKey engineGeneratePrivate(java.security.spec.KeySpec spec)
                throws java.security.spec.InvalidKeySpecException {
            try {
                return platform().generatePrivate(spec);
            } catch (java.security.spec.InvalidKeySpecException e) {
                throw e;
            } catch (java.security.GeneralSecurityException e) {
                throw new java.security.spec.InvalidKeySpecException(e);
            }
        }

        @Override protected <T extends java.security.spec.KeySpec> T engineGetKeySpec(Key key,
                Class<T> spec) throws java.security.spec.InvalidKeySpecException {
            if (key == null || spec == null)
                throw new java.security.spec.InvalidKeySpecException("key and spec are needed");
            if (spec.getName().equals("android.security.keystore.KeyInfo")) {
                return spec.cast(keyInfo(key));
            }
            try {
                return platform().getKeySpec(key, spec);
            } catch (java.security.spec.InvalidKeySpecException e) {
                throw e;
            } catch (java.security.GeneralSecurityException e) {
                throw new java.security.spec.InvalidKeySpecException(e);
            }
        }

        @Override protected Key engineTranslateKey(Key key)
                throws java.security.InvalidKeyException {
            try {
                return platform().translateKey(key);
            } catch (java.security.InvalidKeyException e) {
                throw e;
            } catch (java.security.GeneralSecurityException e) {
                throw new java.security.InvalidKeyException(e);
            }
        }

        private Object keyInfo(Key key) throws java.security.spec.InvalidKeySpecException {
            int size = -1;
            if (key instanceof java.security.interfaces.RSAKey) {
                size = ((java.security.interfaces.RSAKey) key).getModulus().bitLength();
            } else if (key instanceof java.security.interfaces.ECKey) {
                size = ((java.security.interfaces.ECKey) key).getParams().getCurve().getField()
                        .getFieldSize();
            }
            final boolean rsa = "RSA".equals(keyAlgo);
            try {
                // KeyInfo's constructor is the platform's own (hidden from apps); its arguments
                // are those of AOSP's android.security.keystore.KeyInfo.
                java.lang.reflect.Constructor<?> c = Class.forName(
                        "android.security.keystore.KeyInfo").getConstructor(String.class,
                        boolean.class, int.class, int.class, java.util.Date.class,
                        java.util.Date.class, java.util.Date.class, int.class, String[].class,
                        String[].class, String[].class, String[].class, boolean.class, int.class,
                        int.class, boolean.class, boolean.class, boolean.class, boolean.class,
                        boolean.class, int.class, int.class);
                return c.newInstance(null, false, 1 /* ORIGIN_GENERATED */, size, null, null,
                        null, rsa ? 15 : 12 /* encrypt|decrypt|sign|verify, or sign|verify */,
                        rsa ? new String[] {"PKCS1Padding", "OAEPPadding", "NoPadding"}
                            : new String[0],
                        rsa ? new String[] {"PKCS1", "PSS"} : new String[0],
                        new String[] {"NONE", "SHA-1", "SHA-224", "SHA-256", "SHA-384",
                            "SHA-512"},
                        new String[0], false, 0, 0, false, false, false, false, false,
                        0 /* SECURITY_LEVEL_SOFTWARE */, -1 /* UNRESTRICTED_USAGE_COUNT */);
            } catch (Throwable t) {
                throw new java.security.spec.InvalidKeySpecException(
                        "acl keystore: no KeyInfo: " + t);
            }
        }
    }

    // --- KeyPairGenerator.{EC,RSA} under provider "AndroidKeyStore" ---------------------------
    // Generate a real keypair with the default provider, wrap it in a self-signed cert, and persist
    // (private + cert) under the alias. getKey returns the private key; getCertificate the cert.
    public static final class EcKeyPairGenSpi extends KeyPairGenSpi {
        public EcKeyPairGenSpi() { super("EC", "SHA256withECDSA", OID_ECDSA_SHA256, false); }
    }
    public static final class RsaKeyPairGenSpi extends KeyPairGenSpi {
        public RsaKeyPairGenSpi() { super("RSA", "SHA256withRSA", OID_RSA_SHA256, true); }
    }

    public static class KeyPairGenSpi extends KeyPairGeneratorSpi {
        private final String keyAlgo, sigAlgo;
        private final byte[] sigOid;
        private final boolean sigParamsNull;  // RSA sig AlgorithmIdentifier carries an explicit NULL
        private String alias;
        private int keySize;
        private SecureRandom random;

        KeyPairGenSpi(String keyAlgo, String sigAlgo, byte[] sigOid, boolean sigParamsNull) {
            this.keyAlgo = keyAlgo; this.sigAlgo = sigAlgo; this.sigOid = sigOid;
            this.sigParamsNull = sigParamsNull;
            this.keySize = keyAlgo.equals("RSA") ? 2048 : 256;
        }

        @Override public void initialize(int keysize, SecureRandom random) {
            this.keySize = keysize; this.random = random;
        }
        @Override public void initialize(AlgorithmParameterSpec params, SecureRandom random) {
            this.random = random;
            if (params == null) return;
            try {
                Object a = params.getClass().getMethod("getKeystoreAlias").invoke(params);
                if (a != null) alias = a.toString();
            } catch (Throwable ignored) {}
            try {
                Object ks = params.getClass().getMethod("getKeySize").invoke(params);
                if (ks instanceof Integer && (Integer) ks > 0) keySize = (Integer) ks;
            } catch (Throwable ignored) {}
        }

        @Override public KeyPair generateKeyPair() {
            try {
                KeyPairGenerator kpg = KeyPairGenerator.getInstance(keyAlgo,
                        implementer("KeyPairGenerator", keyAlgo));
                if (random != null) kpg.initialize(keySize, random); else kpg.initialize(keySize);
                KeyPair kp = kpg.generateKeyPair();
                if (alias != null) {
                    X509Certificate cert =
                        selfSignedCert(kp, sigAlgo, sigOid, sigParamsNull, alias);
                    byte[] blob = serializeKeyPair(keyAlgo, kp.getPrivate(), cert);
                    if (blob != null) KeystoreBridge.store(appPkg(), alias, blob);
                }
                return kp;
            } catch (Exception e) {
                throw new IllegalStateException("acl keystore: keypair generation failed for "
                        + keyAlgo, e);
            }
        }
    }

    // ---- Minimal self-signed X.509 (v1) certificate builder ----------------------------------
    // No X.509 cert BUILDER is available (the repackaged BouncyCastle ships crypto only, no bcpkix;
    // core-oj has no sun.security.x509 here), and keystore2 — which mints the cert on a device — is
    // absent. So encode a minimal v1 self-signed cert by hand: SubjectPublicKeyInfo is the public
    // key's own DER encoding, TBS is signed with the private key, and CertificateFactory parses the
    // result back (which validates the structure). CN=alias, valid 1970..2049.
    static final byte[] OID_ECDSA_SHA256 = {0x2A, (byte) 0x86, 0x48, (byte) 0xCE, 0x3D, 0x04, 0x03, 0x02};
    static final byte[] OID_RSA_SHA256 = {0x2A, (byte) 0x86, 0x48, (byte) 0x86, (byte) 0xF7, 0x0D, 0x01, 0x01, 0x0B};
    static final byte[] OID_CN = {0x55, 0x04, 0x03};  // 2.5.4.3

    static X509Certificate selfSignedCert(KeyPair kp, String sigAlgo, byte[] sigOid,
                                          boolean sigParamsNull, String cn) throws Exception {
        byte[] spki = kp.getPublic().getEncoded();               // SubjectPublicKeyInfo (raw DER)
        byte[] algId = algorithmIdentifier(sigOid, sigParamsNull);
        byte[] name = derName(cn);
        byte[] validity = der(0x30, concat(
                der(0x17, "700101000000Z".getBytes("US-ASCII")),  // UTCTime notBefore
                der(0x17, "491231235959Z".getBytes("US-ASCII"))));// UTCTime notAfter (=> 2049)
        byte[] serial = der(0x02, new byte[]{0x01});
        byte[] tbs = der(0x30, concat(serial, algId, name, validity, name, spki));

        Signature sig = Signature.getInstance(sigAlgo);
        sig.initSign(kp.getPrivate());
        sig.update(tbs);
        byte[] sigValue = der(0x03, concat(new byte[]{0x00}, sig.sign()));  // BIT STRING (0 unused bits)

        byte[] cert = der(0x30, concat(tbs, algId, sigValue));
        return (X509Certificate) CertificateFactory.getInstance("X.509")
                .generateCertificate(new ByteArrayInputStream(cert));
    }

    // AlgorithmIdentifier ::= SEQUENCE { algorithm OID, parameters ANY OPTIONAL }.
    static byte[] algorithmIdentifier(byte[] oid, boolean paramsNull) {
        byte[] o = der(0x06, oid);
        return der(0x30, paramsNull ? concat(o, der(0x05, new byte[0])) : o);  // 0x05 = NULL
    }
    // Name = SEQUENCE OF SET OF SEQUENCE { CN-OID, UTF8String cn }.
    static byte[] derName(String cn) throws Exception {
        byte[] rdn = der(0x30, concat(der(0x06, OID_CN), der(0x0C, cn.getBytes("UTF-8"))));
        return der(0x30, der(0x31, rdn));  // SEQUENCE( SET( rdn ) )
    }
    // DER tag-length-value. Handles lengths that need the long form (>= 128).
    static byte[] der(int tag, byte[] content) {
        int n = content.length;
        byte[] len;
        if (n < 0x80) {
            len = new byte[]{(byte) n};
        } else {
            int bytes = (n < 0x100) ? 1 : (n < 0x10000) ? 2 : (n < 0x1000000) ? 3 : 4;
            len = new byte[1 + bytes];
            len[0] = (byte) (0x80 | bytes);
            for (int i = 0; i < bytes; i++) len[bytes - i] = (byte) (n >> (8 * i));
        }
        byte[] out = new byte[1 + len.length + n];
        out[0] = (byte) tag;
        System.arraycopy(len, 0, out, 1, len.length);
        System.arraycopy(content, 0, out, 1 + len.length, n);
        return out;
    }
    static byte[] concat(byte[]... parts) {
        int n = 0;
        for (byte[] p : parts) n += p.length;
        byte[] out = new byte[n];
        int o = 0;
        for (byte[] p : parts) { System.arraycopy(p, 0, out, o, p.length); o += p.length; }
        return out;
    }
}
