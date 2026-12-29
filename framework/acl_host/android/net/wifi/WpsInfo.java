// SPDX-License-Identifier: Apache-2.0
// Provenance: clean-room android.net.wifi.WpsInfo; public type surface from AOSP android.jar (API 33) stubs
// (Apache-2.0). No GPL-3.0 sources.
package android.net.wifi;

/** How a Wi-Fi Protected Setup is to run. a4l runs none (WifiManager.startWps). */
public class WpsInfo implements android.os.Parcelable {
    public static final int PBC = 0;
    public static final int DISPLAY = 1;
    public static final int KEYPAD = 2;
    public static final int LABEL = 3;
    public static final int INVALID = 4;

    public int setup = INVALID;
    public String BSSID;
    public String pin = "";

    public WpsInfo() {}
    public WpsInfo(WpsInfo source) {
        if (source == null) return;
        setup = source.setup;
        BSSID = source.BSSID;
        pin = source.pin;
    }

    @Override public int describeContents() { return 0; }
    @Override public void writeToParcel(android.os.Parcel out, int flags) {
        out.writeInt(setup);
        out.writeString(BSSID);
        out.writeString(pin);
    }
    public static final android.os.Parcelable.Creator<WpsInfo> CREATOR =
            new android.os.Parcelable.Creator<WpsInfo>() {
        @Override public WpsInfo createFromParcel(android.os.Parcel in) {
            final WpsInfo i = new WpsInfo();
            i.setup = in.readInt();
            i.BSSID = in.readString();
            i.pin = in.readString();
            return i;
        }
        @Override public WpsInfo[] newArray(int n) { return new WpsInfo[n]; }
    };
}
