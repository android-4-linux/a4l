// SPDX-License-Identifier: Apache-2.0
// Provenance: clean-room android.net.LinkAddress; public method surface from AOSP
// android.jar (API 33) stubs (Apache-2.0). No GPL-3.0 sources.
package android.net;

/** An address on a link with its prefix length, as {@link LinkProperties} lists them. */
public class LinkAddress implements android.os.Parcelable {
    private final java.net.InetAddress address;
    private final int prefixLength;

    LinkAddress(java.net.InetAddress address, int prefixLength) {
        this.address = address;
        this.prefixLength = prefixLength;
    }

    public java.net.InetAddress getAddress() { return address; }
    public int getPrefixLength() { return prefixLength; }
    /** The IFA_F flags of the address; a4l reads none from the host. */
    public int getFlags() { return 0; }
    /** The RT_SCOPE of the address: link (253) for a link-local one, else universe (0). */
    public int getScope() { return address.isLinkLocalAddress() ? 253 : 0; }

    @Override public boolean equals(Object o) {
        if (!(o instanceof LinkAddress)) return false;
        final LinkAddress l = (LinkAddress) o;
        return address.equals(l.address) && prefixLength == l.prefixLength;
    }
    @Override public int hashCode() { return address.hashCode() + 11 * prefixLength; }
    @Override public String toString() { return address.getHostAddress() + "/" + prefixLength; }

    @Override public int describeContents() { return 0; }
    @Override public void writeToParcel(android.os.Parcel out, int flags) {
        out.writeByteArray(address.getAddress());
        out.writeInt(prefixLength);
    }
    public static final android.os.Parcelable.Creator<LinkAddress> CREATOR =
            new android.os.Parcelable.Creator<LinkAddress>() {
        @Override public LinkAddress createFromParcel(android.os.Parcel in) {
            final byte[] b = in.createByteArray();
            final int bits = in.readInt();
            try {
                return new LinkAddress(java.net.InetAddress.getByAddress(b), bits);
            } catch (java.net.UnknownHostException e) {
                return null;
            }
        }
        @Override public LinkAddress[] newArray(int n) { return new LinkAddress[n]; }
    };
}
