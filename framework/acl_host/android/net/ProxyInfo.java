// SPDX-License-Identifier: Apache-2.0
// Provenance: clean-room android.net.ProxyInfo; public type surface from AOSP
// android.jar (API 33) stubs (Apache-2.0). Real ProxyInfo lives in the
// com.android.tethering mainline module (absent from $BOOT), so a4l provides a
// minimal one, populated from the host's proxy configuration. No GPL-3.0 sources.
package android.net;

/**
 * An HTTP proxy configuration, as {@link LinkProperties#getHttpProxy()} reports it.
 * a4l derives this from the host's proxy settings rather than inventing one, so an app
 * that honors the platform proxy reaches the network the same way host programs do.
 */
public class ProxyInfo implements android.os.Parcelable {
    private final String host;
    private final int port;
    private final String exclusionList;

    private ProxyInfo(String host, int port, String exclusionList) {
        this.host = host;
        this.port = port;
        this.exclusionList = exclusionList != null ? exclusionList : "";
    }

    public static ProxyInfo buildDirectProxy(String host, int port) {
        return new ProxyInfo(host, port, "");
    }

    public static ProxyInfo buildDirectProxy(String host, int port,
                                             java.util.List<String> exclList) {
        return new ProxyInfo(host, port, exclList == null ? "" : String.join(",", exclList));
    }

    public String getHost() { return host; }

    public int getPort() { return port; }

    /** Hosts that bypass the proxy, comma-separated (the platform's encoding). */
    public String getExclusionListAsString() { return exclusionList; }

    /** The same hosts, one to an element; empty where there are none. */
    public String[] getExclusionList() {
        if (exclusionList == null || exclusionList.isEmpty()) return new String[0];
        return exclusionList.split(",");
    }

    /** a4l derives proxies from host settings, which carry no PAC script. */
    public Uri getPacFileUrl() { return Uri.EMPTY; }

    public boolean isValid() { return host != null && !host.isEmpty() && port > 0; }

    @Override public String toString() {
        return "ProxyInfo{" + host + ":" + port
                + (exclusionList.isEmpty() ? "" : " exclude=" + exclusionList) + "}";
    }

    public ProxyInfo(ProxyInfo source) {
        this(source == null ? null : source.host, source == null ? 0 : source.port,
                source == null ? "" : source.exclusionList);
    }

    /** a4l runs no PAC script: such a proxy names no host, and is not valid. */
    public static ProxyInfo buildPacProxy(Uri pacUri) { return new ProxyInfo(null, 0, ""); }
    public static ProxyInfo buildPacProxy(Uri pacUri, int port) { return buildPacProxy(pacUri); }

    @Override public int describeContents() { return 0; }
    @Override public void writeToParcel(android.os.Parcel out, int flags) {
        out.writeString(host);
        out.writeInt(port);
        out.writeString(exclusionList);
    }
    public static final android.os.Parcelable.Creator<ProxyInfo> CREATOR =
            new android.os.Parcelable.Creator<ProxyInfo>() {
        @Override public ProxyInfo createFromParcel(android.os.Parcel in) {
            final String h = in.readString();
            final int p = in.readInt();
            return new ProxyInfo(h, p, in.readString());
        }
        @Override public ProxyInfo[] newArray(int n) { return new ProxyInfo[n]; }
    };
}
