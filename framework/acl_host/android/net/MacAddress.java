// SPDX-License-Identifier: Apache-2.0
// Provenance: clean-room android.net.MacAddress; public type surface from AOSP android.jar (API 33) stubs
// (Apache-2.0). No GPL-3.0 sources.
package android.net;

/** A hardware address of six bytes. */
public final class MacAddress implements android.os.Parcelable {
    public static final int TYPE_UNICAST = 1;
    public static final int TYPE_MULTICAST = 2;
    public static final int TYPE_BROADCAST = 3;
    public static final MacAddress BROADCAST_ADDRESS = new MacAddress(0xffffffffffffL);

    private final long mAddr;

    private MacAddress(long addr) { mAddr = addr; }

    public int getAddressType() {
        if (mAddr == BROADCAST_ADDRESS.mAddr) return TYPE_BROADCAST;
        return (mAddr >> 40 & 1) != 0 ? TYPE_MULTICAST : TYPE_UNICAST;
    }
    public boolean isLocallyAssigned() { return (mAddr >> 40 & 2) != 0; }

    public byte[] toByteArray() {
        final byte[] b = new byte[6];
        for (int i = 0; i < 6; i++) b[i] = (byte) (mAddr >> 8 * (5 - i));
        return b;
    }
    public static MacAddress fromBytes(byte[] addr) {
        if (addr == null || addr.length != 6)
            throw new IllegalArgumentException("not a 6 byte address");
        long a = 0;
        for (byte b : addr) a = a << 8 | (b & 0xff);
        return new MacAddress(a);
    }
    public static MacAddress fromString(String addr) {
        final String[] parts = addr.split(":", -1);
        if (parts.length != 6) throw new IllegalArgumentException(addr + " is no MAC address");
        final byte[] b = new byte[6];
        try {
            for (int i = 0; i < 6; i++) {
                final int v = Integer.parseInt(parts[i], 16);
                if (v < 0 || v > 255) throw new NumberFormatException();
                b[i] = (byte) v;
            }
        } catch (NumberFormatException e) {
            throw new IllegalArgumentException(addr + " is no MAC address");
        }
        return fromBytes(b);
    }

    public java.net.Inet6Address getLinkLocalIpv6FromEui48Mac() {
        final byte[] m = toByteArray();
        final byte[] ip = new byte[16];
        ip[0] = (byte) 0xfe;
        ip[1] = (byte) 0x80;
        ip[8] = (byte) (m[0] ^ 2);
        ip[9] = m[1];
        ip[10] = m[2];
        ip[11] = (byte) 0xff;
        ip[12] = (byte) 0xfe;
        ip[13] = m[3];
        ip[14] = m[4];
        ip[15] = m[5];
        try {
            return java.net.Inet6Address.getByAddress(null, ip, 0);
        } catch (java.net.UnknownHostException e) {
            return null;
        }
    }
    public boolean matches(MacAddress base, MacAddress mask) {
        return (mAddr & mask.mAddr) == (base.mAddr & mask.mAddr);
    }

    @Override public String toString() {
        final byte[] b = toByteArray();
        return String.format("%02x:%02x:%02x:%02x:%02x:%02x", b[0], b[1], b[2], b[3], b[4], b[5]);
    }
    @Override public int hashCode() { return Long.hashCode(mAddr); }
    @Override public boolean equals(Object o) {
        return o instanceof MacAddress && ((MacAddress) o).mAddr == mAddr;
    }

    @Override public int describeContents() { return 0; }
    @Override public void writeToParcel(android.os.Parcel out, int flags) {
        out.writeLong(mAddr);
    }
    public static final android.os.Parcelable.Creator<MacAddress> CREATOR =
            new android.os.Parcelable.Creator<MacAddress>() {
        @Override public MacAddress createFromParcel(android.os.Parcel in) {
            return new MacAddress(in.readLong());
        }
        @Override public MacAddress[] newArray(int n) { return new MacAddress[n]; }
    };
}
