// SPDX-License-Identifier: Apache-2.0
// Provenance: clean-room android.net.NetworkCapabilities; public constants +
// hasCapability/hasTransport signatures from AOSP android.jar (API 33) stubs
// (Apache-2.0). No GPL-3.0 sources.
package android.net;

// The capability/transport bits apps (and androidx WorkManager) read off the active
// network. Built by ConnectivityManager from the svc/net snapshot.
public final class NetworkCapabilities implements android.os.Parcelable {
    // Transports (values per AOSP android.jar API 33).
    public static final int TRANSPORT_CELLULAR = 0;
    public static final int TRANSPORT_WIFI = 1;
    public static final int TRANSPORT_ETHERNET = 3;
    // Capabilities.
    public static final int NET_CAPABILITY_NOT_METERED = 11;
    public static final int NET_CAPABILITY_INTERNET = 12;
    public static final int NET_CAPABILITY_NOT_RESTRICTED = 13;
    public static final int NET_CAPABILITY_TRUSTED = 14;
    public static final int NET_CAPABILITY_NOT_VPN = 15;
    public static final int NET_CAPABILITY_VALIDATED = 16;
    public static final int NET_CAPABILITY_NOT_ROAMING = 18;
    public static final int NET_CAPABILITY_FOREGROUND = 19;
    public static final int NET_CAPABILITY_NOT_CONGESTED = 20;
    public static final int NET_CAPABILITY_NOT_SUSPENDED = 21;

    private final int transports;    // bitmask: (1 << TRANSPORT_*)
    private final int capabilities;  // bitmask: (1 << NET_CAPABILITY_*)

    NetworkCapabilities(int transports, int capabilities) {
        this.transports = transports;
        this.capabilities = capabilities;
    }

    /** What Android gives a new one: NOT_RESTRICTED, TRUSTED and NOT_VPN. */
    public NetworkCapabilities() {
        this(0, (1 << NET_CAPABILITY_NOT_RESTRICTED) | (1 << NET_CAPABILITY_TRUSTED)
                | (1 << NET_CAPABILITY_NOT_VPN));
    }
    public NetworkCapabilities(NetworkCapabilities nc) {
        this(nc != null ? nc.transports : 0, nc != null ? nc.capabilities : 0);
    }

    // The network in use was not asked for with a specifier, and no one app made it. Facebook's
    // login screen reads the first.
    public NetworkSpecifier getNetworkSpecifier() { return null; }
    public int getOwnerUid() { return android.os.Process.INVALID_UID; }
    public int[] getEnterpriseIds() { return new int[0]; }
    public boolean hasEnterpriseId(int enterpriseId) { return false; }

    public boolean hasTransport(int transportType) {
        return (transports & (1 << transportType)) != 0;
    }
    public boolean hasCapability(int capability) {
        return capability >= 0 && capability < 32 && (capabilities & (1 << capability)) != 0;
    }
    // The capabilities as a list, lowest first, as from Android 12. Spotify 9 looks through
    // it in its network callback; the method was missing, and the NoSuchMethodError came out
    // of that callback.
    public int[] getCapabilities() {
        final int[] out = new int[Integer.bitCount(capabilities)];
        for (int bit = 0, n = 0; bit < 32; bit++) {
            if ((capabilities & (1 << bit)) != 0) out[n++] = bit;
        }
        return out;
    }
    // Link bandwidth estimates (Kbps). Apps read these for network-quality decisions -- Pandora's
    // PandoraApp.onCreate calls getLinkUpstreamBandwidthKbps(), and a missing method threw
    // NoSuchMethodError that aborted onCreate. a4l has no per-link bandwidth estimate from the host,
    // so report LINK_BANDWIDTH_UNSPECIFIED (0), which is exactly what AOSP returns when unknown.
    public int getLinkUpstreamBandwidthKbps() { return 0; }
    public int getLinkDownstreamBandwidthKbps() { return 0; }
    // Signal strength is likewise unknown; AOSP's sentinel is SIGNAL_STRENGTH_UNSPECIFIED.
    public int getSignalStrength() { return Integer.MIN_VALUE; }
    // Transport-specific info: the WifiInfo of a Wi-Fi network, as from Android 12, and null
    // for any other, which is what AOSP returns for a network with none. It is the access
    // point WifiManager.getConnectionInfo() reports. An app takes its network's SSID and
    // BSSID from here (Sonos's network monitors do).
    public android.net.TransportInfo getTransportInfo() {
        if (!hasTransport(TRANSPORT_WIFI)) return null;
        try {
            return new android.net.wifi.WifiManager().getConnectionInfo();
        } catch (RuntimeException e) {
            return null;
        }
    }

    // Build from ConnectivityManager's packed native state word (see ConnectivityManager).
    static NetworkCapabilities fromPacked(int st) {
        int caps = 0, trans = 0;
        boolean connected = (st & 0x1) != 0;
        boolean validated = (st & 0x2) != 0;
        boolean metered = (st & 0x4) != 0;
        int t = (st >> 3) & 0x7;   // 0 none, 1 wifi, 2 ethernet, 3 cellular
        if (connected) caps |= (1 << NET_CAPABILITY_INTERNET);
        // What every network has on Android unless it is a VPN or one kept for a few apps,
        // and what the one in use has: the host's network is neither, and a4l runs one app,
        // in the foreground. An app takes a network without NOT_RESTRICTED for one it may
        // not use: Spotify 9 counts itself offline on it.
        if (connected) {
            caps |= (1 << NET_CAPABILITY_NOT_RESTRICTED) | (1 << NET_CAPABILITY_TRUSTED)
                    | (1 << NET_CAPABILITY_NOT_VPN) | (1 << NET_CAPABILITY_FOREGROUND)
                    | (1 << NET_CAPABILITY_NOT_CONGESTED) | (1 << NET_CAPABILITY_NOT_SUSPENDED);
        }
        if (validated) caps |= (1 << NET_CAPABILITY_VALIDATED);
        if (!metered)  caps |= (1 << NET_CAPABILITY_NOT_METERED);
        if (t != 3)    caps |= (1 << NET_CAPABILITY_NOT_ROAMING);  // only cellular roams
        if (t == 1)      trans |= (1 << TRANSPORT_WIFI);
        else if (t == 2) trans |= (1 << TRANSPORT_ETHERNET);
        else if (t == 3) trans |= (1 << TRANSPORT_CELLULAR);
        return new NetworkCapabilities(trans, caps);
    }

    @Override public int describeContents() { return 0; }
    @Override public void writeToParcel(android.os.Parcel out, int flags) {
        out.writeInt(transports);
        out.writeInt(capabilities);
    }
    public static final android.os.Parcelable.Creator<NetworkCapabilities> CREATOR =
            new android.os.Parcelable.Creator<NetworkCapabilities>() {
        @Override public NetworkCapabilities createFromParcel(android.os.Parcel in) {
            final int t = in.readInt();
            return new NetworkCapabilities(t, in.readInt());
        }
        @Override public NetworkCapabilities[] newArray(int n) { return new NetworkCapabilities[n]; }
    };
}
