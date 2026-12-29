// SPDX-License-Identifier: Apache-2.0
// Provenance: clean-room android.net.wifi.WifiManager; public type surface from AOSP
// android.jar (API 33) stubs (Apache-2.0). Backed by svc/net (the host connectivity
// daemon — NetworkManager's WirelessEnabled + the wireless device's active access
// point) through the native seam below. No GPL-3.0 sources.
package android.net.wifi;

/**
 * a4l Wi-Fi shim: the real android.net.wifi.* live in the com.android.wifi mainline
 * module, absent from an apex-split host image, so this minimal clean-room class sits
 * on the boot classpath and answers from the host network daemon via svc/net.
 *
 * <p>Reads are genuine: {@link #isWifiEnabled} follows the host's wireless radio
 * switch, and {@link #getConnectionInfo} reports the access point the host is actually
 * associated with (SSID, BSSID, signal, frequency, negotiated rate).
 *
 * <p>Mutations are not: a4l will not reconfigure the host's networking on an app's
 * behalf, so {@link #setWifiEnabled} refuses (returning false, exactly as the platform
 * does for non-privileged apps since API 29) and scans are not started. Multicast and
 * Wi-Fi locks are accepted and tracked but hold nothing — a desktop host has no
 * multicast filter or Wi-Fi power-save state to suspend, so there is nothing to
 * release; apps that acquire them (mDNS/SSDP discovery, react-native-udp) work
 * unchanged.
 */
public class WifiManager {
    public static final int WIFI_STATE_DISABLING = 0;
    public static final int WIFI_STATE_DISABLED = 1;
    public static final int WIFI_STATE_ENABLING = 2;
    public static final int WIFI_STATE_ENABLED = 3;
    public static final int WIFI_STATE_UNKNOWN = 4;

    // Wi-Fi lock modes (android.net.wifi.WifiManager).
    public static final int WIFI_MODE_FULL = 1;
    public static final int WIFI_MODE_SCAN_ONLY = 2;
    public static final int WIFI_MODE_FULL_HIGH_PERF = 3;
    public static final int WIFI_MODE_FULL_LOW_LATENCY = 4;

    // Broadcast actions apps filter on (declared so filters/constants resolve).
    public static final String WIFI_STATE_CHANGED_ACTION = "android.net.wifi.WIFI_STATE_CHANGED";
    public static final String NETWORK_STATE_CHANGED_ACTION =
            "android.net.wifi.STATE_CHANGE";
    public static final String SCAN_RESULTS_AVAILABLE_ACTION =
            "android.net.wifi.SCAN_RESULTS";
    public static final String EXTRA_WIFI_STATE = "wifi_state";

    // svc/net seam: [enabled, connected, rssi(dBm), linkSpeed(Mbps), frequency(MHz)].
    private static native int[] nWifiSnapshot();
    private static native String nSsid();
    private static native String nBssid();
    // Bit 0: 5 GHz. Bit 1: 6 GHz.
    private static native int nBands();

    public WifiManager() {}

    private static int[] snapshot() {
        try {
            int[] s = nWifiSnapshot();
            if (s != null && s.length >= 5) return s;
        } catch (Throwable ignored) { /* natives absent */ }
        return new int[]{0, 0, -127, -1, 0};  // no wireless device visible
    }

    private static int bands() {
        try { return nBands(); }
        catch (Throwable ignored) { return 0; }
    }

    private static String ssid() {
        try { String s = nSsid(); return s != null ? s : ""; }
        catch (Throwable ignored) { return ""; }
    }

    private static String bssid() {
        try { String s = nBssid(); return s != null ? s : ""; }
        catch (Throwable ignored) { return ""; }
    }

    /** True when the host's wireless radio is switched on. */
    public boolean isWifiEnabled() { return snapshot()[0] != 0; }

    public int getWifiState() {
        return isWifiEnabled() ? WIFI_STATE_ENABLED : WIFI_STATE_DISABLED;
    }

    /**
     * a4l does not reconfigure host networking for an app. The platform likewise
     * refuses for ordinary apps from API 29 onward, so returning false is the same
     * answer a modern device gives.
     */
    public boolean setWifiEnabled(boolean enabled) { return false; }

    /** The current association, from the host's active access point. */
    public WifiInfo getConnectionInfo() {
        int[] s = snapshot();
        final boolean connected = s[1] != 0;
        return new WifiInfo(connected, connected ? ssid() : "", connected ? bssid() : "",
                            s[2], s[3], s[4]);
    }

    /**
     * The address, netmask, gateway and name servers of the network {@link #getConnectionInfo}
     * is about. All 0 when not connected. The host is not asked for its lease, so the server
     * and the lease time are 0 too.
     */
    public android.net.DhcpInfo getDhcpInfo() {
        final android.net.DhcpInfo d = new android.net.DhcpInfo();
        if (snapshot()[1] == 0) return d;
        final android.net.LinkProperties lp = new android.net.LinkProperties();
        for (android.net.LinkAddress a : lp.getLinkAddresses()) {
            if (!(a.getAddress() instanceof java.net.Inet4Address)) continue;
            d.ipAddress = packed(a.getAddress());
            final int bits = a.getPrefixLength();
            // The first `bits` bits of the address, whose first octet is the low byte.
            d.netmask = bits <= 0 ? 0 : Integer.reverseBytes(-1 << (32 - Math.min(bits, 32)));
            break;
        }
        for (java.net.InetAddress a : lp.getDnsServers()) {
            if (!(a instanceof java.net.Inet4Address)) continue;
            if (d.dns1 == 0) {
                d.dns1 = packed(a);
            } else {
                d.dns2 = packed(a);
                break;
            }
        }
        d.gateway = gateway(lp.getInterfaceName());
        return d;
    }

    private static int packed(java.net.InetAddress a) {
        final byte[] b = a.getAddress();
        return (b[0] & 0xff) | (b[1] & 0xff) << 8 | (b[2] & 0xff) << 16 | (b[3] & 0xff) << 24;
    }

    // The gateway of the interface's IPv4 default route. /proc/net/route writes an address as
    // the kernel holds it, which on a little-endian host is how DhcpInfo packs it.
    private static int gateway(String iface) {
        if (iface == null) return 0;
        try (java.io.BufferedReader r = new java.io.BufferedReader(
                new java.io.FileReader("/proc/net/route"))) {
            String line;
            while ((line = r.readLine()) != null) {
                final String[] f = line.trim().split("\\s+");
                if (f.length < 8 || !iface.equals(f[0]) || !"00000000".equals(f[1])
                        || !"00000000".equals(f[7])) continue;
                return (int) Long.parseLong(f[2], 16);
            }
        } catch (java.io.IOException | RuntimeException ignored) { }
        return 0;
    }

    /** No scan is initiated (a4l does not drive the host's wireless device). */
    public boolean startScan() { return false; }

    /** a4l surfaces no scan results; callers must tolerate an empty list. */
    public java.util.List<ScanResult> getScanResults() {
        return java.util.Collections.emptyList();
    }

    /** Whether the host's Wi-Fi hardware has a channel it may use there, as the kernel says. */
    public boolean is5GHzBandSupported() { return (bands() & 1) != 0; }
    public boolean is6GHzBandSupported() { return (bands() & 2) != 0; }
    public boolean isScanAlwaysAvailable() { return false; }
    /** No: a4l has no Wi-Fi Direct (WifiP2pManager), whatever the hardware can do. */
    public boolean isP2pSupported() { return false; }

    /**
     * Map an RSSI to a bucket in {@code [0, numLevels)}, using the platform's linear
     * fit over the usable range (-100 dBm .. -55 dBm).
     */
    public static int calculateSignalLevel(int rssi, int numLevels) {
        if (numLevels <= 1) return 0;
        final int min = -100, max = -55;
        if (rssi <= min) return 0;
        if (rssi >= max) return numLevels - 1;
        final float range = max - min;
        return (int) ((float) (rssi - min) * (numLevels - 1) / range);
    }

    /** Signed difference of two RSSI values, as the platform defines it. */
    public static int compareSignalLevel(int rssiA, int rssiB) { return rssiA - rssiB; }

    public MulticastLock createMulticastLock(String tag) { return new MulticastLock(tag); }

    public WifiLock createWifiLock(int lockType, String tag) { return new WifiLock(tag); }

    public WifiLock createWifiLock(String tag) { return new WifiLock(tag); }

    /**
     * On a device this suspends the Wi-Fi multicast filter so the app can receive
     * multicast/broadcast packets (mDNS, SSDP). A Linux host applies no such filter to
     * its wireless interface, so there is nothing to suspend: the lock is tracked for
     * correct {@link #isHeld} semantics and otherwise does nothing. Apps that rely on
     * multicast reception keep working because the packets were never filtered.
     */
    public static class MulticastLock {
        private final String tag;
        private boolean referenceCounted = true;
        private int refCount;

        MulticastLock(String tag) { this.tag = tag; }

        public void acquire() {
            synchronized (this) { if (referenceCounted) refCount++; else refCount = 1; }
        }

        public void release() {
            synchronized (this) {
                if (referenceCounted) {
                    if (refCount > 0) refCount--;
                } else {
                    refCount = 0;
                }
            }
        }

        public void setReferenceCounted(boolean value) {
            synchronized (this) { referenceCounted = value; }
        }

        public boolean isHeld() { synchronized (this) { return refCount > 0; } }

        @Override public String toString() { return "MulticastLock{" + tag + " held=" + isHeld() + "}"; }
    }

    /**
     * On a device this keeps the Wi-Fi radio out of power-save while held. The host's
     * wireless power management is the operating system's business, not an app's, so
     * a4l tracks the lock without changing host state. (A wake lock — which a4l does
     * honor — is the mechanism that actually keeps the machine awake; see svc/power.)
     */
    public static class WifiLock {
        private final String tag;
        private boolean referenceCounted = true;
        private int refCount;

        WifiLock(String tag) { this.tag = tag; }

        public void setWorkSource(android.os.WorkSource ws) {}

        public void acquire() {
            synchronized (this) { if (referenceCounted) refCount++; else refCount = 1; }
        }

        public void release() {
            synchronized (this) {
                if (referenceCounted) {
                    if (refCount > 0) refCount--;
                } else {
                    refCount = 0;
                }
            }
        }

        public void setReferenceCounted(boolean value) {
            synchronized (this) { referenceCounted = value; }
        }

        public boolean isHeld() { synchronized (this) { return refCount > 0; } }

        @Override public String toString() { return "WifiLock{" + tag + " held=" + isHeld() + "}"; }
    }

    // ── What a4l does not do for an app ───────────────────────────────────────────────────
    // The answers are those of a device whose hardware has not the feature, or of Android 10 and
    // later to an app that may not configure networks. Without the methods an app that only
    // asked was ended by a NoSuchMethodError.
    public boolean is60GHzBandSupported() { return false; }
    public boolean isStaApConcurrencySupported() { return false; }
    public boolean isStaConcurrencyForLocalOnlyConnectionsSupported() { return false; }
    public boolean isMakeBeforeBreakWifiSwitchingSupported() { return false; }
    public boolean isStaConcurrencyForMultiInternetSupported() { return false; }
    public boolean isDeviceToApRttSupported() { return false; }
    public boolean isPreferredNetworkOffloadSupported() { return false; }
    public boolean isTdlsSupported() { return false; }
    public boolean isEnhancedPowerReportingSupported() { return false; }
    public boolean isStaBridgedApConcurrencySupported() { return false; }
    public boolean isBridgedApConcurrencySupported() { return false; }
    public boolean isWpa3SaeSupported() { return false; }
    public boolean isWpa3SuiteBSupported() { return false; }
    public boolean isEnhancedOpenSupported() { return false; }
    public boolean isEasyConnectSupported() { return false; }
    public boolean isEasyConnectEnrolleeResponderModeSupported() { return false; }
    public boolean isWapiSupported() { return false; }
    public boolean isWpa3SaePublicKeySupported() { return false; }
    public boolean isPasspointTermsAndConditionsSupported() { return false; }
    public boolean isWpa3SaeH2eSupported() { return false; }
    public boolean isWifiDisplayR2Supported() { return false; }
    public boolean isDecoratedIdentitySupported() { return false; }
    public boolean isTrustOnFirstUseSupported() { return false; }
    public boolean isEasyConnectDppAkmSupported() { return false; }
    public boolean isAutoWakeupEnabled() { return false; }
    public boolean isWifiPasspointEnabled() { return false; }
    public boolean is24GHzBandSupported() { return true; }
    public boolean isWifiStandardSupported(int standard) {
        return standard == ScanResult.WIFI_STANDARD_LEGACY
                || standard == ScanResult.WIFI_STANDARD_11N;
    }
    public boolean isScanThrottleEnabled() { return true; }
    public boolean isCarrierNetworkOffloadEnabled(int subscriptionId, boolean merged) {
        return false;
    }
    public int getStaConcurrencyForMultiInternetMode() { return 0; }

    public int getMaxSignalLevel() { return 4; }
    public int calculateSignalLevel(int rssi) {
        return calculateSignalLevel(rssi, getMaxSignalLevel() + 1);
    }

    @Deprecated public java.util.List<WifiConfiguration> getConfiguredNetworks() {
        return java.util.Collections.emptyList();
    }
    public java.util.List<WifiConfiguration> getCallerConfiguredNetworks() {
        return java.util.Collections.emptyList();
    }
    @Deprecated public int addNetwork(WifiConfiguration config) { return -1; }
    @Deprecated public int updateNetwork(WifiConfiguration config) { return -1; }
    @Deprecated public boolean removeNetwork(int netId) { return false; }
    public boolean removeNonCallerConfiguredNetworks() { return false; }
    @Deprecated public boolean enableNetwork(int netId, boolean attemptConnect) { return false; }
    @Deprecated public boolean disableNetwork(int netId) { return false; }
    @Deprecated public boolean disconnect() { return false; }
    @Deprecated public boolean reconnect() { return false; }
    @Deprecated public boolean reassociate() { return false; }
    @Deprecated public boolean pingSupplicant() { return isWifiEnabled(); }
    @Deprecated public boolean saveConfiguration() { return false; }
    public void allowAutojoinGlobal(boolean allowAutojoin) {}
    public void queryAutojoinGlobal(java.util.concurrent.Executor executor,
            java.util.function.Consumer<Boolean> results) {
        executor.execute(() -> results.accept(true));
    }
    public void setTdlsEnabled(java.net.InetAddress remote, boolean enable) {}
    public void setTdlsEnabledWithMacAddress(String remote, boolean enable) {}

    /** STATUS_NETWORK_SUGGESTIONS_ERROR_APP_DISALLOWED. */
    public int addNetworkSuggestions(java.util.List<WifiNetworkSuggestion> l) { return 2; }
    public int removeNetworkSuggestions(java.util.List<WifiNetworkSuggestion> l) { return 0; }
    public int removeNetworkSuggestions(java.util.List<WifiNetworkSuggestion> l, int action) {
        return 0;
    }
    public java.util.List<WifiNetworkSuggestion> getNetworkSuggestions() {
        return java.util.Collections.emptyList();
    }
    public int getMaxNumberOfNetworkSuggestionsPerApp() { return 1024; }
    public void removePasspointConfiguration(String fqdn) {
        throw new IllegalArgumentException("no such configuration");
    }
    public java.util.List getPasspointConfigurations() {
        return java.util.Collections.emptyList();
    }
    public void flushPasspointAnqpCache() {}

    public abstract static class ScanResultsCallback {
        public ScanResultsCallback() {}
        public abstract void onScanResultsAvailable();
    }
    public void registerScanResultsCallback(java.util.concurrent.Executor executor,
            ScanResultsCallback callback) {}
    public void unregisterScanResultsCallback(ScanResultsCallback callback) {}

    public abstract static class SubsystemRestartTrackingCallback {
        public SubsystemRestartTrackingCallback() {}
        public abstract void onSubsystemRestarting();
        public abstract void onSubsystemRestarted();
    }
    public void registerSubsystemRestartTrackingCallback(java.util.concurrent.Executor executor,
            SubsystemRestartTrackingCallback callback) {}
    public void unregisterSubsystemRestartTrackingCallback(
            SubsystemRestartTrackingCallback callback) {}

    public interface SuggestionConnectionStatusListener {
        void onConnectionStatus(WifiNetworkSuggestion suggestion, int failureReason);
    }
    public void addSuggestionConnectionStatusListener(java.util.concurrent.Executor executor,
            SuggestionConnectionStatusListener listener) {}
    public void removeSuggestionConnectionStatusListener(
            SuggestionConnectionStatusListener listener) {}
    public interface SuggestionUserApprovalStatusListener {
        void onUserApprovalStatusChange(int status);
    }
    public void addSuggestionUserApprovalStatusListener(java.util.concurrent.Executor executor,
            SuggestionUserApprovalStatusListener listener) {}
    public void removeSuggestionUserApprovalStatusListener(
            SuggestionUserApprovalStatusListener listener) {}

    @Deprecated public abstract static class WpsCallback {
        public WpsCallback() {}
        public abstract void onStarted(String pin);
        public abstract void onSucceeded();
        public abstract void onFailed(int reason);
    }
    /** Fails, as it does on Android 9 and later. */
    @Deprecated public void startWps(WpsInfo config, WpsCallback listener) {
        if (listener != null) listener.onFailed(0);
    }
    @Deprecated public void cancelWps(WpsCallback listener) {
        if (listener != null) listener.onFailed(0);
    }

    /** A hotspot of the app's own. a4l opens none. */
    public static class LocalOnlyHotspotCallback {
        public static final int REQUEST_REGISTERED = 0;
        public static final int ERROR_NO_CHANNEL = 1;
        public static final int ERROR_GENERIC = 2;
        public static final int ERROR_INCOMPATIBLE_MODE = 3;
        public static final int ERROR_TETHERING_DISALLOWED = 4;
        public LocalOnlyHotspotCallback() {}
        public void onStarted(LocalOnlyHotspotReservation reservation) {}
        public void onStopped() {}
        public void onFailed(int reason) {}
    }
    public class LocalOnlyHotspotReservation implements AutoCloseable {
        private LocalOnlyHotspotReservation() {}
        @Deprecated public WifiConfiguration getWifiConfiguration() { return null; }
        @Override public void close() {}
    }
    public void startLocalOnlyHotspot(LocalOnlyHotspotCallback callback,
            android.os.Handler handler) {
        if (callback == null) return;
        (handler != null ? handler : new android.os.Handler(android.os.Looper.getMainLooper()))
                .post(() -> callback.onFailed(LocalOnlyHotspotCallback.ERROR_GENERIC));
    }
}
