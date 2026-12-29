// SPDX-License-Identifier: Apache-2.0
// Provenance: clean-room android.net.wifi.WifiInfo; public type surface from AOSP
// android.jar (API 33) stubs (Apache-2.0). Values are a point-in-time snapshot of
// the host wireless association, taken from svc/net (NetworkManager's active
// access point) via WifiManager's native seam. No GPL-3.0 sources.
package android.net.wifi;

/**
 * A snapshot of the current Wi-Fi association, as {@link WifiManager#getConnectionInfo}
 * returns it. Backed by the host network daemon's view of the wireless device — SSID,
 * BSSID, signal strength, frequency and negotiated rate all come from the access point
 * the host is actually associated with.
 *
 * <p>When the host has no wireless device, the radio is off, or nothing is associated,
 * the accessors return the same "not connected" values a device reports in that state
 * ({@code <unknown ssid>}, a null BSSID, network id -1).
 */
public class WifiInfo
        implements android.net.TransportInfo, android.os.Parcelable {
    /** Android's sentinel for an unavailable SSID (matches the platform constant). */
    public static final String SSID_NONE = "<unknown ssid>";

    /** A link speed the host does not report. */
    public static final int LINK_SPEED_UNKNOWN = -1;
    /** A security type the host does not report. */
    public static final int SECURITY_TYPE_UNKNOWN = -1;

    private final boolean connected;
    private final String ssid;      // unquoted, "" when unknown
    private final String bssid;     // "" when unknown
    private final int rssi;
    private final int linkSpeed;
    private final int frequency;

    WifiInfo(boolean connected, String ssid, String bssid, int rssi, int linkSpeed, int frequency) {
        this.connected = connected;
        this.ssid = ssid != null ? ssid : "";
        this.bssid = bssid != null ? bssid : "";
        this.rssi = rssi;
        this.linkSpeed = linkSpeed;
        this.frequency = frequency;
    }

    /** The SSID, double-quoted as the platform returns it, or {@code <unknown ssid>}. */
    public String getSSID() {
        if (!connected || ssid.isEmpty()) return SSID_NONE;
        return "\"" + ssid + "\"";
    }

    /** The associated access point's hardware address, or null when not associated. */
    public String getBSSID() { return (connected && !bssid.isEmpty()) ? bssid : null; }

    /** Signal strength in dBm (-127 when unknown). */
    public int getRssi() { return rssi; }

    /** Negotiated link speed in Mbps, or -1 when unknown. */
    public int getLinkSpeed() { return linkSpeed; }

    /** Channel frequency in MHz (0 when unknown). */
    public int getFrequency() { return frequency; }

    /** The transmit rate in Mbps: the negotiated rate, which is the one the host reports. */
    public int getTxLinkSpeedMbps() { return linkSpeed > 0 ? linkSpeed : LINK_SPEED_UNKNOWN; }

    /** The host reports one rate for the link and none for receive alone. */
    public int getRxLinkSpeedMbps() { return LINK_SPEED_UNKNOWN; }

    /** The most the link could carry; the host does not say. */
    public int getMaxSupportedTxLinkSpeedMbps() { return LINK_SPEED_UNKNOWN; }
    public int getMaxSupportedRxLinkSpeedMbps() { return LINK_SPEED_UNKNOWN; }

    /** The 802.11 generation of the link; the host does not say which. */
    public int getWifiStandard() { return ScanResult.WIFI_STANDARD_UNKNOWN; }

    /** How the association is secured; the host's snapshot does not carry it. */
    public int getCurrentSecurityType() { return SECURITY_TYPE_UNKNOWN; }

    /** a4l exposes a single association; 0 when connected, -1 (NONE) otherwise. */
    public int getNetworkId() { return connected ? 0 : -1; }

    public boolean getHiddenSSID() { return false; }

    /**
     * Android returns this anonymised address to apps that lack location permission
     * (the platform stopped handing out the real MAC in API 23); a4l always does, since
     * exposing the host's hardware address to an app would be worse than a device.
     */
    public String getMacAddress() { return "02:00:00:00:00:00"; }

    /**
     * The IPv4 address on the network, as the platform packs it: the first octet in the low
     * byte. It is the address of the interface the default route leaves by, which is the
     * network this is the Wi-Fi of. 0 when not connected, or with no IPv4 address there.
     */
    public int getIpAddress() {
        if (!connected) return 0;
        try {
            for (android.net.LinkAddress a : new android.net.LinkProperties().getLinkAddresses()) {
                final byte[] b = a.getAddress().getAddress();
                if (b.length != 4) continue;
                return (b[0] & 0xff) | (b[1] & 0xff) << 8 | (b[2] & 0xff) << 16
                        | (b[3] & 0xff) << 24;
            }
        } catch (RuntimeException ignored) { }
        return 0;
    }

    public SupplicantState getSupplicantState() {
        return connected ? SupplicantState.COMPLETED : SupplicantState.DISCONNECTED;
    }

    @Override public String toString() {
        return "WifiInfo{SSID=" + getSSID() + ", BSSID=" + getBSSID() + ", rssi=" + rssi
                + ", linkSpeed=" + linkSpeed + ", frequency=" + frequency + "}";
    }

    /** What a supplicant state means for the network as a whole. */
    public static android.net.NetworkInfo.DetailedState getDetailedStateOf(SupplicantState s) {
        switch (s) {
            case SCANNING:
                return android.net.NetworkInfo.DetailedState.SCANNING;
            case AUTHENTICATING:
            case ASSOCIATING:
            case ASSOCIATED:
            case FOUR_WAY_HANDSHAKE:
            case GROUP_HANDSHAKE:
                return android.net.NetworkInfo.DetailedState.CONNECTING;
            case COMPLETED:
                return android.net.NetworkInfo.DetailedState.OBTAINING_IPADDR;
            case DISCONNECTED:
            case INTERFACE_DISABLED:
                return android.net.NetworkInfo.DetailedState.DISCONNECTED;
            case UNINITIALIZED:
                return android.net.NetworkInfo.DetailedState.IDLE;
            case INVALID:
                return android.net.NetworkInfo.DetailedState.FAILED;
            default:  // DORMANT, INACTIVE
                return android.net.NetworkInfo.DetailedState.DISCONNECTED;
        }
    }

    public boolean isRestricted() { return false; }
    public String getPasspointFqdn() { return null; }
    public String getPasspointProviderFriendlyName() { return null; }
    /** SubscriptionManager.INVALID_SUBSCRIPTION_ID: no carrier's network. */
    public int getSubscriptionId() { return -1; }
    /** The beacon is not read. */
    public java.util.List<ScanResult.InformationElement> getInformationElements() { return null; }
    public android.net.MacAddress getApMldMacAddress() { return null; }
    public int getApMloLinkId() { return -1; }
    public java.util.List<MloLink> getAffiliatedMloLinks() {
        return java.util.Collections.emptyList();
    }
    public long getApplicableRedactions() { return 0; }
    public WifiInfo makeCopy(long redactions) {
        return new WifiInfo(connected, ssid, bssid, rssi, linkSpeed, frequency);
    }

    @Override public int describeContents() { return 0; }
    @Override public void writeToParcel(android.os.Parcel out, int flags) {
        out.writeInt(connected ? 1 : 0);
        out.writeString(ssid);
        out.writeString(bssid);
        out.writeInt(rssi);
        out.writeInt(linkSpeed);
        out.writeInt(frequency);
    }
    public static final android.os.Parcelable.Creator<WifiInfo> CREATOR =
            new android.os.Parcelable.Creator<WifiInfo>() {
        @Override public WifiInfo createFromParcel(android.os.Parcel in) {
            final boolean on = in.readInt() != 0;
            final String s = in.readString();
            final String b = in.readString();
            final int r = in.readInt();
            final int l = in.readInt();
            return new WifiInfo(on, s, b, r, l, in.readInt());
        }
        @Override public WifiInfo[] newArray(int n) { return new WifiInfo[n]; }
    };
}
