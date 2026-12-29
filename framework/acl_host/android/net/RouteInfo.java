// SPDX-License-Identifier: Apache-2.0
// Provenance: clean-room android.net.RouteInfo; public type surface from AOSP android.jar (API 33) stubs
// (Apache-2.0). No GPL-3.0 sources.
package android.net;

/** One route of a network, as {@link LinkProperties#getRoutes} lists them. */
public final class RouteInfo implements android.os.Parcelable {
    public static final int RTN_UNICAST = 1;
    public static final int RTN_UNREACHABLE = 7;
    public static final int RTN_THROW = 9;

    private final IpPrefix destination;
    private final java.net.InetAddress gateway;  // null: on the link
    private final String iface;

    RouteInfo(IpPrefix destination, java.net.InetAddress gateway, String iface) {
        this.destination = destination;
        this.gateway = gateway;
        this.iface = iface;
    }

    public IpPrefix getDestination() { return destination; }
    public java.net.InetAddress getGateway() { return gateway; }
    public String getInterface() { return iface; }
    public int getType() { return RTN_UNICAST; }
    public boolean hasGateway() { return gateway != null; }
    public boolean isDefaultRoute() { return destination.getPrefixLength() == 0; }
    public boolean matches(java.net.InetAddress address) { return destination.contains(address); }

    @Override public String toString() {
        return destination + " -> " + (gateway == null ? "" : gateway.getHostAddress()) + " "
                + iface;
    }
    @Override public int hashCode() {
        return java.util.Objects.hash(destination, gateway, iface);
    }
    @Override public boolean equals(Object o) {
        if (!(o instanceof RouteInfo)) return false;
        final RouteInfo r = (RouteInfo) o;
        return destination.equals(r.destination) && java.util.Objects.equals(gateway, r.gateway)
                && java.util.Objects.equals(iface, r.iface);
    }

    @Override public int describeContents() { return 0; }
    @Override public void writeToParcel(android.os.Parcel out, int flags) {
        out.writeParcelable(destination, flags);
        out.writeByteArray(gateway == null ? null : gateway.getAddress());
        out.writeString(iface);
    }
    public static final android.os.Parcelable.Creator<RouteInfo> CREATOR =
            new android.os.Parcelable.Creator<RouteInfo>() {
        @Override public RouteInfo createFromParcel(android.os.Parcel in) {
            final IpPrefix to = in.readParcelable(IpPrefix.class.getClassLoader());
            final byte[] b = in.createByteArray();
            java.net.InetAddress by = null;
            try {
                if (b != null) by = java.net.InetAddress.getByAddress(b);
            } catch (java.net.UnknownHostException e) {
                // On the link, then.
            }
            return new RouteInfo(to, by, in.readString());
        }
        @Override public RouteInfo[] newArray(int n) { return new RouteInfo[n]; }
    };
}
