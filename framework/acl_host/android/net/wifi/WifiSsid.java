// SPDX-License-Identifier: Apache-2.0
// Provenance: clean-room android.net.wifi.WifiSsid; public type surface from AOSP android.jar (API 33) stubs
// (Apache-2.0). No GPL-3.0 sources.
package android.net.wifi;

/** The name of a Wi-Fi network, as its bytes. */
public final class WifiSsid implements android.os.Parcelable {
    private final byte[] bytes;

    WifiSsid(byte[] bytes) { this.bytes = bytes; }

    public static WifiSsid fromBytes(byte[] ssid) {
        if (ssid != null && ssid.length > 32)
            throw new IllegalArgumentException("an SSID of " + ssid.length + " bytes");
        return new WifiSsid(ssid == null ? new byte[0] : ssid.clone());
    }
    public byte[] getBytes() { return bytes.clone(); }

    /** Quoted where it is text, else in hex, as Android writes it. */
    @Override public String toString() {
        final String s = new String(bytes, java.nio.charset.StandardCharsets.UTF_8);
        if (s.indexOf('\ufffd') < 0) return "\"" + s + "\"";
        final StringBuilder b = new StringBuilder();
        for (byte x : bytes) b.append(String.format("%02x", x));
        return b.toString();
    }
    @Override public int hashCode() { return java.util.Arrays.hashCode(bytes); }
    @Override public boolean equals(Object o) {
        return o instanceof WifiSsid && java.util.Arrays.equals(bytes, ((WifiSsid) o).bytes);
    }

    @Override public int describeContents() { return 0; }
    @Override public void writeToParcel(android.os.Parcel out, int flags) {
        out.writeByteArray(bytes);
    }
    public static final android.os.Parcelable.Creator<WifiSsid> CREATOR =
            new android.os.Parcelable.Creator<WifiSsid>() {
        @Override public WifiSsid createFromParcel(android.os.Parcel in) {
            return new WifiSsid(in.createByteArray());
        }
        @Override public WifiSsid[] newArray(int n) { return new WifiSsid[n]; }
    };
}
