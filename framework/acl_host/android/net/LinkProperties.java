// SPDX-License-Identifier: Apache-2.0
// Provenance: clean-room android.net.LinkProperties; public type surface from AOSP
// android.jar (API 33) stubs (Apache-2.0). Real LinkProperties lives in the
// com.android.tethering mainline module (absent from $BOOT), so a4l provides a
// minimal one. No GPL-3.0 sources.
package android.net;

// a4l connectivity shim (see android.net.Network): the properties of the single default
// network. Chromium's WebView (AndroidNetworkLibrary/DnsConfigServiceAndroid) reads DNS
// config from here to seed its built-in async resolver. a4l models a single default
// network mirroring the host, so report the host's resolv.conf nameservers — otherwise
// the WebView's DnsConfig is empty ("Failed to read DnsConfig") and every hostname (e.g.
// map tile servers) fails to resolve, leaving remote content blank.
public final class LinkProperties implements android.os.Parcelable {
    // What an app set on its own copy; null: the host's.
    private String setInterface, setDomains;
    private java.util.List<LinkAddress> setAddresses;
    private java.util.List<java.net.InetAddress> setDns;
    private java.net.Inet4Address dhcpServer;
    private Integer setMtu;
    private ProxyInfo setProxy;
    private IpPrefix nat64;
    private final java.util.List<RouteInfo> added = new java.util.ArrayList<RouteInfo>();

    public LinkProperties() {}

    public java.util.List<java.net.InetAddress> getDnsServers() {
        if (setDns != null) return new java.util.ArrayList<java.net.InetAddress>(setDns);
        java.util.List<java.net.InetAddress> out = new java.util.ArrayList<java.net.InetAddress>();
        try (java.io.BufferedReader r = new java.io.BufferedReader(
                new java.io.FileReader("/etc/resolv.conf"))) {
            String line;
            while ((line = r.readLine()) != null) {
                line = line.trim();
                if (line.startsWith("#") || !line.startsWith("nameserver")) continue;
                String[] parts = line.split("\\s+");
                if (parts.length < 2) continue;
                try {
                    // Numeric literal only — no DNS lookup (would recurse / need the servers).
                    out.add(java.net.InetAddress.getByName(parts[1]));
                } catch (Throwable ignored) {}
            }
        } catch (Throwable ignored) {}
        return out;
    }
    /**
     * The host's HTTP proxy, or null when it has none (the common desktop case, and the
     * truthful answer — apps then connect directly, exactly as host programs do).
     *
     * <p>Read from the standard proxy environment (http_proxy, falling back to
     * https_proxy, with no_proxy as the exclusion list) — the convention every Linux
     * program honors and which a launched app inherits. A desktop-only proxy set
     * solely in GNOME's gsettings and never exported to the environment is not seen
     * here; that is a known fidelity gap rather than a fabricated value.
     */
    public ProxyInfo getHttpProxy() {
        if (setProxy != null) return setProxy;
        String spec = System.getenv("http_proxy");
        if (spec == null || spec.isEmpty()) spec = System.getenv("https_proxy");
        if (spec == null || spec.isEmpty()) spec = System.getenv("HTTP_PROXY");
        if (spec == null || spec.isEmpty()) return null;
        try {
            // Accept both "host:port" and a full "http://user:pass@host:port/" URL.
            String s = spec.trim();
            int scheme = s.indexOf("://");
            if (scheme >= 0) s = s.substring(scheme + 3);
            int slash = s.indexOf('/');
            if (slash >= 0) s = s.substring(0, slash);
            int at = s.lastIndexOf('@');
            if (at >= 0) s = s.substring(at + 1);          // strip credentials
            int colon = s.lastIndexOf(':');
            String h = colon > 0 ? s.substring(0, colon) : s;
            int p = colon > 0 ? Integer.parseInt(s.substring(colon + 1)) : 80;
            if (h.isEmpty() || p <= 0) return null;

            String no = System.getenv("no_proxy");
            if (no == null || no.isEmpty()) no = System.getenv("NO_PROXY");
            java.util.List<String> excl = new java.util.ArrayList<String>();
            if (no != null) {
                for (String e : no.split(",")) {
                    String t = e.trim();
                    if (!t.isEmpty()) excl.add(t);
                }
            }
            return ProxyInfo.buildDirectProxy(h, p, excl);
        } catch (Throwable ignored) {
            return null;  // malformed proxy spec: behave as if unset
        }
    }

    public String getDomains() { return setDomains; }
    /** The interface the default route leaves by, or null when the host has no route. */
    public String getInterfaceName() {
        if (setInterface != null) return setInterface;
        final java.net.NetworkInterface nif = routeInterface();
        return nif != null ? nif.getName() : null;
    }

    /** That interface's addresses with their prefix lengths; empty when there is none. */
    public java.util.List<LinkAddress> getLinkAddresses() {
        if (setAddresses != null) return new java.util.ArrayList<LinkAddress>(setAddresses);
        final java.util.List<LinkAddress> out = new java.util.ArrayList<LinkAddress>();
        final java.net.NetworkInterface nif = routeInterface();
        if (nif == null) return out;
        try {
            for (java.net.InterfaceAddress a : nif.getInterfaceAddresses()) {
                if (a.getAddress() != null) {
                    out.add(new LinkAddress(a.getAddress(), a.getNetworkPrefixLength()));
                }
            }
        } catch (RuntimeException ignored) {}
        return out;
    }

    /** That interface's MTU, or 0 (unset, as Android reports it) when it is not known. */
    public int getMtu() {
        if (setMtu != null) return setMtu;
        final java.net.NetworkInterface nif = routeInterface();
        try {
            return nif != null ? Math.max(nif.getMTU(), 0) : 0;
        } catch (java.io.IOException e) {
            return 0;
        }
    }

    // The interface of the IPv4 default route (/proc/net/route: destination and mask both
    // zero, lowest metric), else of the IPv6 one (/proc/net/ipv6_route: prefix length 0).
    private static java.net.NetworkInterface routeInterface() {
        String name = null;
        long best = Long.MAX_VALUE;
        try (java.io.BufferedReader r = new java.io.BufferedReader(
                new java.io.FileReader("/proc/net/route"))) {
            String line = r.readLine();  // header
            while ((line = r.readLine()) != null) {
                final String[] f = line.trim().split("\\s+");
                if (f.length < 8 || !"00000000".equals(f[1]) || !"00000000".equals(f[7])) continue;
                final long metric = Long.parseLong(f[6]);
                if (metric < best) {
                    best = metric;
                    name = f[0];
                }
            }
        } catch (java.io.IOException | RuntimeException ignored) {}
        if (name == null) {
            try (java.io.BufferedReader r = new java.io.BufferedReader(
                    new java.io.FileReader("/proc/net/ipv6_route"))) {
                String line;
                while ((line = r.readLine()) != null) {
                    final String[] f = line.trim().split("\\s+");
                    if (f.length < 10 || !"00".equals(f[1]) || "lo".equals(f[9])) continue;
                    final long metric = Long.parseLong(f[5], 16);
                    if (metric < best) {
                        best = metric;
                        name = f[9];
                    }
                }
            } catch (java.io.IOException | RuntimeException ignored) {}
        }
        try {
            return name != null ? java.net.NetworkInterface.getByName(name) : null;
        } catch (java.io.IOException e) {
            return null;
        }
    }
    public boolean isPrivateDnsActive() { return false; }
    public String getPrivateDnsServerName() { return null; }

    public void setInterfaceName(String iface) { setInterface = iface; }
    public void setLinkAddresses(java.util.Collection<LinkAddress> addresses) {
        setAddresses = new java.util.ArrayList<LinkAddress>(addresses);
    }
    public void setDnsServers(java.util.Collection<java.net.InetAddress> servers) {
        setDns = new java.util.ArrayList<java.net.InetAddress>(servers);
    }
    public void setDomains(String domains) { setDomains = domains; }
    public void setMtu(int mtu) { setMtu = mtu; }
    public void setHttpProxy(ProxyInfo proxy) { setProxy = proxy; }
    /** The host is not asked for its lease. */
    public java.net.Inet4Address getDhcpServerAddress() { return dhcpServer; }
    public void setDhcpServerAddress(java.net.Inet4Address address) { dhcpServer = address; }
    public IpPrefix getNat64Prefix() { return nat64; }
    public void setNat64Prefix(IpPrefix prefix) { nat64 = prefix; }
    public boolean isWakeOnLanSupported() { return false; }

    public boolean addRoute(RouteInfo route) { return !added.contains(route) && added.add(route); }
    /** The host's IPv4 routes of the interface, and those an app added. */
    public java.util.List<RouteInfo> getRoutes() {
        final java.util.List<RouteInfo> out = new java.util.ArrayList<RouteInfo>(added);
        final String iface = getInterfaceName();
        if (iface == null) return out;
        try (java.io.BufferedReader r = new java.io.BufferedReader(
                new java.io.FileReader("/proc/net/route"))) {
            String line = r.readLine();  // header
            while ((line = r.readLine()) != null) {
                final String[] f = line.trim().split("\\s+");
                if (f.length < 8 || !iface.equals(f[0])) continue;
                final long by = Long.parseLong(f[2], 16);
                out.add(new RouteInfo(new IpPrefix(ipv4(Long.parseLong(f[1], 16)),
                        Long.bitCount(Long.parseLong(f[7], 16))), by == 0 ? null : ipv4(by),
                        iface));
            }
        } catch (java.io.IOException | RuntimeException ignored) {}
        return out;
    }
    // The kernel writes an address as it holds it: the first octet in the low byte.
    private static java.net.InetAddress ipv4(long v) throws java.net.UnknownHostException {
        return java.net.InetAddress.getByAddress(new byte[] {(byte) v, (byte) (v >> 8),
                (byte) (v >> 16), (byte) (v >> 24)});
    }

    public void clear() {
        setInterface = setDomains = null;
        setAddresses = null;
        setDns = null;
        dhcpServer = null;
        setMtu = null;
        setProxy = null;
        nat64 = null;
        added.clear();
    }

    // There is one network, which the process that reads it asks for itself; only what an app
    // set travels.
    @Override public int describeContents() { return 0; }
    @Override public void writeToParcel(android.os.Parcel out, int flags) {
        out.writeString(setInterface);
        out.writeString(setDomains);
        out.writeTypedList(setAddresses);
        out.writeInt(setDns == null ? -1 : setDns.size());
        if (setDns != null) {
            for (java.net.InetAddress d : setDns) out.writeByteArray(d.getAddress());
        }
        out.writeValue(setMtu);
        out.writeParcelable(setProxy, flags);
        out.writeParcelable(nat64, flags);
        out.writeTypedList(added);
    }
    public static final android.os.Parcelable.Creator<LinkProperties> CREATOR =
            new android.os.Parcelable.Creator<LinkProperties>() {
        @Override public LinkProperties createFromParcel(android.os.Parcel in) {
            final LinkProperties lp = new LinkProperties();
            lp.setInterface = in.readString();
            lp.setDomains = in.readString();
            lp.setAddresses = in.createTypedArrayList(LinkAddress.CREATOR);
            final int n = in.readInt();
            if (n >= 0) lp.setDns = new java.util.ArrayList<java.net.InetAddress>();
            for (int i = 0; i < n; i++) {
                try {
                    lp.setDns.add(java.net.InetAddress.getByAddress(in.createByteArray()));
                } catch (java.net.UnknownHostException e) {
                    // Not an address: left out.
                }
            }
            lp.setMtu = (Integer) in.readValue(null);
            lp.setProxy = in.readParcelable(ProxyInfo.class.getClassLoader());
            lp.nat64 = in.readParcelable(IpPrefix.class.getClassLoader());
            in.readTypedList(lp.added, RouteInfo.CREATOR);
            return lp;
        }
        @Override public LinkProperties[] newArray(int n) { return new LinkProperties[n]; }
    };
}
