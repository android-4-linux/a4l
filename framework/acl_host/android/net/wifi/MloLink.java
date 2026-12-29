// SPDX-License-Identifier: Apache-2.0
// Provenance: clean-room android.net.wifi.MloLink; public type surface from AOSP android.jar (API 33) stubs
// (Apache-2.0). No GPL-3.0 sources.
package android.net.wifi;

/** One link of a Wi-Fi 7 connection. The host does not tell of any, so none is made. */
public final class MloLink implements android.os.Parcelable {
    public static final int INVALID_MLO_LINK_ID = -1;
    public static final int MLO_LINK_STATE_INVALID = 0;
    public static final int MLO_LINK_STATE_UNASSOCIATED = 1;
    public static final int MLO_LINK_STATE_ACTIVE = 2;
    public static final int MLO_LINK_STATE_IDLE = 3;

    private MloLink() {}

    public int getBand() { return ScanResult.UNSPECIFIED; }
    public int getChannel() { return 0; }
    public int getLinkId() { return INVALID_MLO_LINK_ID; }
    public int getState() { return MLO_LINK_STATE_INVALID; }
    public android.net.MacAddress getApMacAddress() { return null; }
    public android.net.MacAddress getStaMacAddress() { return null; }

    @Override public int describeContents() { return 0; }
    @Override public void writeToParcel(android.os.Parcel out, int flags) {}
    public static final android.os.Parcelable.Creator<MloLink> CREATOR =
            new android.os.Parcelable.Creator<MloLink>() {
        @Override public MloLink createFromParcel(android.os.Parcel in) {
            return new MloLink();
        }
        @Override public MloLink[] newArray(int n) { return new MloLink[n]; }
    };
}
