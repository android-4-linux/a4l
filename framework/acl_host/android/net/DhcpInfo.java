// SPDX-License-Identifier: Apache-2.0
// Provenance: clean-room android.net.DhcpInfo; public type surface from AOSP android.jar
// (API 33) stubs (Apache-2.0). No GPL-3.0 sources.
package android.net;

import android.os.Parcel;
import android.os.Parcelable;

/**
 * What {@link android.net.wifi.WifiManager#getDhcpInfo} returns. Each address is an IPv4 one
 * packed with its first octet in the low byte; 0 is one that is not known.
 */
public class DhcpInfo implements Parcelable {
    public int ipAddress;
    public int gateway;
    public int netmask;
    public int dns1;
    public int dns2;
    public int serverAddress;
    /** Seconds. */
    public int leaseDuration;

    public DhcpInfo() {}

    private static String dotted(int a) {
        return (a & 0xff) + "." + (a >>> 8 & 0xff) + "." + (a >>> 16 & 0xff) + "." + (a >>> 24);
    }

    @Override public String toString() {
        return "ipaddr " + dotted(ipAddress) + " gateway " + dotted(gateway) + " netmask "
                + dotted(netmask) + " dns1 " + dotted(dns1) + " dns2 " + dotted(dns2)
                + " DHCP server " + dotted(serverAddress) + " lease " + leaseDuration
                + " seconds";
    }

    @Override public int describeContents() { return 0; }

    @Override public void writeToParcel(Parcel dest, int flags) {
        dest.writeInt(ipAddress);
        dest.writeInt(gateway);
        dest.writeInt(netmask);
        dest.writeInt(dns1);
        dest.writeInt(dns2);
        dest.writeInt(serverAddress);
        dest.writeInt(leaseDuration);
    }

    public static final Creator<DhcpInfo> CREATOR = new Creator<DhcpInfo>() {
        @Override public DhcpInfo createFromParcel(Parcel in) {
            final DhcpInfo d = new DhcpInfo();
            d.ipAddress = in.readInt();
            d.gateway = in.readInt();
            d.netmask = in.readInt();
            d.dns1 = in.readInt();
            d.dns2 = in.readInt();
            d.serverAddress = in.readInt();
            d.leaseDuration = in.readInt();
            return d;
        }
        @Override public DhcpInfo[] newArray(int size) { return new DhcpInfo[size]; }
    };
}
