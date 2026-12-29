// SPDX-License-Identifier: Apache-2.0
// Provenance: clean-room android.net.NetworkInfo (+ State); public method + enum
// surface from AOSP android.jar (API 33) stubs (Apache-2.0). Legacy API kept for
// apps that predate NetworkCapabilities. No GPL-3.0 sources.
package android.net;

// Parcelable: CONNECTIVITY_ACTION carries one.
public class NetworkInfo implements android.os.Parcelable {
    public enum State { CONNECTING, CONNECTED, SUSPENDED, DISCONNECTING, DISCONNECTED, UNKNOWN }
    public enum DetailedState {
        IDLE, SCANNING, CONNECTING, AUTHENTICATING, OBTAINING_IPADDR, CONNECTED, SUSPENDED,
        DISCONNECTING, DISCONNECTED, FAILED, BLOCKED, VERIFYING_POOR_LINK, CAPTIVE_PORTAL_CHECK
    }

    private boolean connected;
    private DetailedState detailed;  // what an app set; null: as `connected` says
    private String reason, extraInfo, subtypeName = "";
    private int subtype;
    private final int type;  // legacy ConnectivityManager.TYPE_*

    NetworkInfo(boolean connected, int type) {
        this.connected = connected;
        this.type = type;
    }

    @Override public int describeContents() { return 0; }
    @Override public void writeToParcel(android.os.Parcel out, int flags) {
        out.writeInt(connected ? 1 : 0);
        out.writeInt(type);
    }
    public static final android.os.Parcelable.Creator<NetworkInfo> CREATOR =
            new android.os.Parcelable.Creator<NetworkInfo>() {
        @Override public NetworkInfo createFromParcel(android.os.Parcel in) {
            final boolean connected = in.readInt() != 0;
            return new NetworkInfo(connected, in.readInt());
        }
        @Override public NetworkInfo[] newArray(int n) { return new NetworkInfo[n]; }
    };

    public boolean isConnected() { return connected; }
    public boolean isConnectedOrConnecting() { return connected; }
    public boolean isAvailable() { return connected; }
    public State getState() { return connected ? State.CONNECTED : State.DISCONNECTED; }
    public int getType() { return type; }
    public String getTypeName() {
        switch (type) {
            case ConnectivityManager.TYPE_WIFI: return "WIFI";
            case ConnectivityManager.TYPE_MOBILE: return "MOBILE";
            case ConnectivityManager.TYPE_ETHERNET: return "ETHERNET";
            default: return "NONE";
        }
    }
    // a4l has no mobile-network subtype; chromium's NetworkChangeNotifier reads these for the
    // connection-type/subtype it reports to WebView. Report unknown subtype + a plain connected state.
    public int getSubtype() { return subtype; }                 // TelephonyManager.NETWORK_TYPE_UNKNOWN
    public String getSubtypeName() { return subtypeName; }
    public DetailedState getDetailedState() {
        if (detailed != null) return detailed;
        return connected ? DetailedState.CONNECTED : DetailedState.DISCONNECTED;
    }
    public String getReason() { return reason; }
    public String getExtraInfo() { return extraInfo; }
    public boolean isRoaming() { return false; }
    public boolean isFailover() { return false; }

    public NetworkInfo(int type, int subtype, String typeName, String subtypeName) {
        this(false, type);
        this.subtype = subtype;
        this.subtypeName = subtypeName;
    }
    public void setDetailedState(DetailedState detailedState, String reason, String extraInfo) {
        this.detailed = detailedState;
        this.connected = detailedState == DetailedState.CONNECTED;
        this.reason = reason;
        this.extraInfo = extraInfo;
    }
}
