// SPDX-License-Identifier: Apache-2.0
// Provenance: clean-room android.net.wifi.WifiConfiguration; public type surface from AOSP android.jar (API 33) stubs
// (Apache-2.0). No GPL-3.0 sources.
package android.net.wifi;

/**
 * A network an app describes. a4l does not configure the host's networks for an app, so one
 * is taken by WifiManager.addNetwork only to be refused, as Android 10 and later refuse it.
 */
@Deprecated
public class WifiConfiguration implements android.os.Parcelable {
    public static class KeyMgmt {
        private KeyMgmt() {}
        public static final int NONE = 0;
        public static final int WPA_PSK = 1;
        public static final int WPA_EAP = 2;
        public static final int IEEE8021X = 3;
        public static final int SAE = 8;
        public static final int OWE = 9;
        public static final int SUITE_B_192 = 10;
        public static final String varName = "key_mgmt";
        public static final String[] strings = {"NONE", "WPA_PSK", "WPA_EAP", "IEEE8021X",
                "WPA2_PSK", "OSEN", "FT_PSK", "FT_EAP", "SAE", "OWE", "SUITE_B_192"};
    }
    public static class Protocol {
        private Protocol() {}
        public static final int WPA = 0;
        public static final int RSN = 1;
        public static final String varName = "proto";
        public static final String[] strings = {"WPA", "RSN", "OSEN", "WAPI"};
    }
    public static class AuthAlgorithm {
        private AuthAlgorithm() {}
        public static final int OPEN = 0;
        public static final int SHARED = 1;
        public static final int LEAP = 2;
        public static final int SAE = 3;
        public static final String varName = "auth_alg";
        public static final String[] strings = {"OPEN", "SHARED", "LEAP", "SAE"};
    }
    public static class PairwiseCipher {
        private PairwiseCipher() {}
        public static final int NONE = 0;
        public static final int TKIP = 1;
        public static final int CCMP = 2;
        public static final int GCMP_256 = 3;
        public static final String varName = "pairwise";
        public static final String[] strings = {"NONE", "TKIP", "CCMP", "GCMP_256", "SMS4",
                "GCMP_128"};
    }
    public static class GroupCipher {
        private GroupCipher() {}
        public static final int WEP40 = 0;
        public static final int WEP104 = 1;
        public static final int TKIP = 2;
        public static final int CCMP = 3;
        public static final int GCMP_256 = 5;
        public static final String varName = "group";
        public static final String[] strings = {"WEP40", "WEP104", "TKIP", "CCMP",
                "GTK_NOT_USED", "GCMP_256", "SMS4", "GCMP_128"};
    }
    public static class GroupMgmtCipher {
        private GroupMgmtCipher() {}
        public static final int BIP_CMAC_256 = 0;
        public static final int BIP_GMAC_128 = 1;
        public static final int BIP_GMAC_256 = 2;
    }
    public static class Status {
        private Status() {}
        public static final int CURRENT = 0;
        public static final int DISABLED = 1;
        public static final int ENABLED = 2;
        public static final String[] strings = {"current", "disabled", "enabled"};
    }

    public int networkId = -1;
    public int status;
    public String SSID;
    public String BSSID;
    public String FQDN;
    public String providerFriendlyName;
    public String preSharedKey;
    public String[] wepKeys = new String[4];
    public int wepTxKeyIndex;
    public int priority;
    public boolean hiddenSSID;
    public boolean isHomeProviderNetwork;
    public long[] roamingConsortiumIds;
    public java.util.BitSet allowedKeyManagement = new java.util.BitSet();
    public java.util.BitSet allowedProtocols = new java.util.BitSet();
    public java.util.BitSet allowedAuthAlgorithms = new java.util.BitSet();
    public java.util.BitSet allowedPairwiseCiphers = new java.util.BitSet();
    public java.util.BitSet allowedGroupCiphers = new java.util.BitSet();
    public java.util.BitSet allowedGroupManagementCiphers = new java.util.BitSet();
    public java.util.BitSet allowedSuiteBCiphers = new java.util.BitSet();
    private android.net.ProxyInfo proxy;

    public WifiConfiguration() {}
    public WifiConfiguration(WifiConfiguration o) {
        networkId = o.networkId;
        status = o.status;
        SSID = o.SSID;
        BSSID = o.BSSID;
        FQDN = o.FQDN;
        providerFriendlyName = o.providerFriendlyName;
        preSharedKey = o.preSharedKey;
        wepKeys = o.wepKeys.clone();
        wepTxKeyIndex = o.wepTxKeyIndex;
        priority = o.priority;
        hiddenSSID = o.hiddenSSID;
        isHomeProviderNetwork = o.isHomeProviderNetwork;
        roamingConsortiumIds = o.roamingConsortiumIds;
        allowedKeyManagement = (java.util.BitSet) o.allowedKeyManagement.clone();
        allowedProtocols = (java.util.BitSet) o.allowedProtocols.clone();
        allowedAuthAlgorithms = (java.util.BitSet) o.allowedAuthAlgorithms.clone();
        allowedPairwiseCiphers = (java.util.BitSet) o.allowedPairwiseCiphers.clone();
        allowedGroupCiphers = (java.util.BitSet) o.allowedGroupCiphers.clone();
        allowedGroupManagementCiphers =
                (java.util.BitSet) o.allowedGroupManagementCiphers.clone();
        allowedSuiteBCiphers = (java.util.BitSet) o.allowedSuiteBCiphers.clone();
        proxy = o.proxy;
    }

    /** One of WifiInfo's SECURITY_TYPE values, as the key management it stands for. */
    public void setSecurityParams(int securityType) {
        allowedKeyManagement.clear();
        switch (securityType) {
            case 2: allowedKeyManagement.set(KeyMgmt.WPA_PSK); break;
            case 3:
            case 9: allowedKeyManagement.set(KeyMgmt.WPA_EAP); break;
            case 4: allowedKeyManagement.set(KeyMgmt.SAE); break;
            case 5: allowedKeyManagement.set(KeyMgmt.SUITE_B_192); break;
            case 6: allowedKeyManagement.set(KeyMgmt.OWE); break;
            default: allowedKeyManagement.set(KeyMgmt.NONE);
        }
    }
    public String getKey() { return SSID; }
    public boolean isPasspoint() { return FQDN != null && !FQDN.isEmpty(); }
    public android.net.ProxyInfo getHttpProxy() { return proxy; }
    public void setHttpProxy(android.net.ProxyInfo httpProxy) { proxy = httpProxy; }
    public android.net.MacAddress getRandomizedMacAddress() {
        return android.net.MacAddress.fromString("02:00:00:00:00:00");
    }

    @Override public int describeContents() { return 0; }
    @Override public void writeToParcel(android.os.Parcel out, int flags) {
        out.writeInt(networkId);
        out.writeInt(status);
        out.writeString(SSID);
        out.writeString(BSSID);
        out.writeString(FQDN);
        out.writeString(preSharedKey);
        out.writeInt(hiddenSSID ? 1 : 0);
        out.writeLongArray(allowedKeyManagement.toLongArray());
    }
    public static final android.os.Parcelable.Creator<WifiConfiguration> CREATOR =
            new android.os.Parcelable.Creator<WifiConfiguration>() {
        @Override public WifiConfiguration createFromParcel(android.os.Parcel in) {
            final WifiConfiguration c = new WifiConfiguration();
            c.networkId = in.readInt();
            c.status = in.readInt();
            c.SSID = in.readString();
            c.BSSID = in.readString();
            c.FQDN = in.readString();
            c.preSharedKey = in.readString();
            c.hiddenSSID = in.readInt() != 0;
            c.allowedKeyManagement = java.util.BitSet.valueOf(in.createLongArray());
            return c;
        }
        @Override public WifiConfiguration[] newArray(int n) { return new WifiConfiguration[n]; }
    };
}
