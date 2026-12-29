// SPDX-License-Identifier: Apache-2.0
// Provenance: clean-room android.net.IpPrefix; public type surface from AOSP android.jar (API 33) stubs
// (Apache-2.0). No GPL-3.0 sources.
package android.net;

/** A range of addresses: one address, and how many of its leading bits count. */
public final class IpPrefix implements android.os.Parcelable {
    private final java.net.InetAddress address;
    private final int bits;

    public IpPrefix(java.net.InetAddress address, int prefixLength) {
        final byte[] b = address.getAddress();
        if (prefixLength < 0 || prefixLength > b.length * 8)
            throw new IllegalArgumentException("prefix length " + prefixLength);
        this.address = masked(b, prefixLength);
        this.bits = prefixLength;
    }

    private static java.net.InetAddress masked(byte[] b, int bits) {
        for (int i = 0; i < b.length; i++) {
            final int keep = Math.max(0, Math.min(8, bits - 8 * i));
            b[i] &= (byte) (0xff << (8 - keep));
        }
        try {
            return java.net.InetAddress.getByAddress(b);
        } catch (java.net.UnknownHostException e) {
            throw new IllegalArgumentException(e);
        }
    }

    public java.net.InetAddress getAddress() { return address; }
    public byte[] getRawAddress() { return address.getAddress(); }
    public int getPrefixLength() { return bits; }
    public boolean contains(java.net.InetAddress a) {
        final byte[] b = a.getAddress();
        return b.length == address.getAddress().length && masked(b, bits).equals(address);
    }

    @Override public String toString() { return address.getHostAddress() + "/" + bits; }
    @Override public int hashCode() { return address.hashCode() + 11 * bits; }
    @Override public boolean equals(Object o) {
        return o instanceof IpPrefix && ((IpPrefix) o).address.equals(address)
                && ((IpPrefix) o).bits == bits;
    }

    @Override public int describeContents() { return 0; }
    @Override public void writeToParcel(android.os.Parcel out, int flags) {
        out.writeByteArray(getRawAddress());
        out.writeInt(bits);
    }
    public static final android.os.Parcelable.Creator<IpPrefix> CREATOR =
            new android.os.Parcelable.Creator<IpPrefix>() {
        @Override public IpPrefix createFromParcel(android.os.Parcel in) {
            final byte[] b = in.createByteArray();
            final int n = in.readInt();
            try {
                return new IpPrefix(java.net.InetAddress.getByAddress(b), n);
            } catch (java.net.UnknownHostException e) {
                return null;
            }
        }
        @Override public IpPrefix[] newArray(int n) { return new IpPrefix[n]; }
    };
}
