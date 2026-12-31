// SPDX-License-Identifier: Apache-2.0
// Provenance: clean-room android.net.ConnectivityManager (+ NetworkCallback);
// public method surface from AOSP android.jar (API 33) stubs (Apache-2.0). Backed
// by a4l's svc/net host D-Bus connectivity backend via the nGetState() native
// (see src/svc/net/connectivity_jni.cpp). No GPL-3.0 sources.
package android.net;

import android.content.Intent;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.Looper;

import java.util.concurrent.CopyOnWriteArrayList;

// a4l connectivity manager: instead of transacting with a (missing) system
// ConnectivityService over Binder, it reads the host connectivity daemon
// (systemd-networkd / NetworkManager / ConnMan) that svc/net translates.
public class ConnectivityManager {
    // Legacy network types (AOSP android.jar API 33) for getActiveNetworkInfo().
    public static final int TYPE_MOBILE = 0;
    public static final int TYPE_WIFI = 1;
    public static final int TYPE_ETHERNET = 9;

    // Data Saver (restrict-background) policy states.
    public static final int RESTRICT_BACKGROUND_STATUS_DISABLED = 1;
    public static final int RESTRICT_BACKGROUND_STATUS_WHITELISTED = 2;
    public static final int RESTRICT_BACKGROUND_STATUS_ENABLED = 3;

    // The broadcast older apps listen for, and its extras.
    public static final String CONNECTIVITY_ACTION = "android.net.conn.CONNECTIVITY_CHANGE";
    public static final String EXTRA_NETWORK_INFO = "networkInfo";
    public static final String EXTRA_NETWORK_TYPE = "networkType";
    public static final String EXTRA_NO_CONNECTIVITY = "noConnectivity";

    // A registered callback and what it was last told. An app gets a new ConnectivityManager
    // from each getSystemService(), so the registrations are the process's, not the object's.
    private static final class Registration {
        final NetworkCallback cb;
        final NetworkRequest request;  // null: whatever network the host has
        final Handler handler;
        volatile boolean live = true;
        private boolean first = true;
        private int told;  // the packed state, 0 for no network

        Registration(NetworkCallback cb, NetworkRequest request, Handler handler) {
            this.cb = cb;
            this.request = request;
            this.handler = handler;
        }

        // Bring the callback up to the state as it is now: on the registering thread at
        // first, and on the handler's after a change. The lock, which nothing but this
        // registration takes, keeps the two from running at once; the later one finds
        // nothing new to tell.
        synchronized void tell() {
            if (!live) return;
            final int now = matched(nGetState());
            final int before = told;
            final boolean was = first;
            first = false;
            told = now;
            if (now == 0) {
                // A request that is not met hears nothing until it is.
                if (before != 0 || (was && request == null)) cb.onLost(Network.DEFAULT);
                return;
            }
            if (now == before) return;
            final boolean another = before == 0 || transport(before) != transport(now);
            if (another) cb.onAvailable(Network.DEFAULT);
            if (!live) return;
            cb.onCapabilitiesChanged(Network.DEFAULT, NetworkCapabilities.fromPacked(now));
            // The link's properties follow the capabilities, as on Android. An app takes its
            // interface and its address on the network from here.
            if (another && live) cb.onLinkPropertiesChanged(Network.DEFAULT, new LinkProperties());
            // Then whether the app is kept from the network, which it never is here. androidx
            // WorkManager takes the network for missing until it has heard this too.
            if (another && live) cb.onBlockedStatusChanged(Network.DEFAULT, false);
        }

        // The request's time has run out.
        synchronized void expire() {
            if (told != 0 || !live) return;
            live = false;
            registrations.remove(this);
            cb.onUnavailable();
        }

        private int matched(int st) {
            if ((st & 0x1) == 0) return 0;
            return request == null || matches(request, NetworkCapabilities.fromPacked(st)) ? st : 0;
        }
    }
    private static final CopyOnWriteArrayList<Registration> registrations =
            new CopyOnWriteArrayList<>();

    // Where callbacks registered without a handler are told of changes: as on Android, a
    // thread of the process's own.
    private static Handler sDefaultHandler;
    private static synchronized Handler defaultHandler() {
        if (sDefaultHandler == null) {
            final HandlerThread t = new HandlerThread("ConnectivityThread");
            t.start();
            sDefaultHandler = new Handler(t.getLooper());
        }
        return sDefaultHandler;
    }

    // Hands CONNECTIVITY_ACTION to the app's receivers. HostBootstrap, which is on the app's
    // class path and cannot be named from here, gives it at startup.
    private static volatile java.util.function.Consumer<Intent> sBroadcaster;
    public static void setBroadcaster(java.util.function.Consumer<Intent> b) { sBroadcaster = b; }

    // The host's network changed. svc/net calls this on its own thread, with the D-Bus
    // connection's lock held: it only posts, and what is told is read when the post runs.
    private static void onStateChanged() {
        for (final Registration r : registrations) {
            r.handler.post(new Runnable() { @Override public void run() { r.tell(); } });
        }
        if (sBroadcaster == null || Looper.getMainLooper() == null) return;
        new Handler(Looper.getMainLooper()).post(new Runnable() {
            @Override public void run() { broadcast(); }
        });
    }

    // Main thread only. The legacy type last sent, -1 for no network, -2 before the first; and
    // the type of the last network there was, which the broadcast names when it is gone.
    private static int sSent = -2;
    private static int sLastType = TYPE_ETHERNET;
    private static void broadcast() {
        final int st = nGetState();
        final boolean connected = (st & 0x1) != 0;
        if (connected) sLastType = legacyType(transport(st));
        final int now = connected ? sLastType : -1;
        if (now == sSent) return;
        sSent = now;
        final Intent i = new Intent(CONNECTIVITY_ACTION);
        i.putExtra(EXTRA_NETWORK_INFO, new NetworkInfo(connected, sLastType));
        i.putExtra(EXTRA_NETWORK_TYPE, sLastType);
        if (!connected) i.putExtra(EXTRA_NO_CONNECTIVITY, true);
        sBroadcaster.accept(i);
    }

    private static int transport(int packed) { return (packed >> 3) & 0x7; }

    public ConnectivityManager() {}

    public Network getActiveNetwork() {
        return (nGetState() & 0x1) != 0 ? Network.DEFAULT : null;
    }

    public NetworkCapabilities getNetworkCapabilities(Network network) {
        if (network == null) return null;
        return NetworkCapabilities.fromPacked(nGetState());
    }

    public NetworkInfo getActiveNetworkInfo() {
        int st = nGetState();
        if ((st & 0x1) == 0) return null;
        return new NetworkInfo(true, legacyType(transport(st)));
    }

    public boolean isActiveNetworkMetered() {
        return (nGetState() & 0x4) != 0;
    }

    // Data Saver: a desktop/embedded host has no per-app background-data restriction, so background
    // data is always unrestricted. Apps gate background sync/prefetch on this during startup — a
    // missing method is a NoSuchMethodError that aborts Application.onCreate (and with it the app's
    // dependency-injection graph), which is how it surfaced (Pandora's PandoraApp.onCreate).
    public int getRestrictBackgroundStatus() {
        return RESTRICT_BACKGROUND_STATUS_DISABLED;
    }

    // a4l models a single default network; report its info for any live Network. Chromium's
    // AndroidNetworkLibrary/NetworkChangeNotifier reads this for the WebView network state.
    public NetworkInfo getNetworkInfo(Network network) {
        if (network == null) return null;
        return getActiveNetworkInfo();
    }
    public NetworkInfo getNetworkInfo(int networkType) {
        return getActiveNetworkInfo();
    }
    public Network[] getAllNetworks() {
        return getActiveNetwork() != null ? new Network[]{ Network.DEFAULT } : new Network[0];
    }
    public NetworkInfo[] getAllNetworkInfo() {
        NetworkInfo ni = getActiveNetworkInfo();
        return ni != null ? new NetworkInfo[]{ ni } : new NetworkInfo[0];
    }
    public LinkProperties getLinkProperties(Network network) {
        return network != null ? new LinkProperties() : null;
    }

    public void registerDefaultNetworkCallback(NetworkCallback cb) { register(null, cb, null); }
    public void registerDefaultNetworkCallback(NetworkCallback cb, Handler h) {
        register(null, cb, h);
    }
    public void registerNetworkCallback(NetworkRequest req, NetworkCallback cb) {
        register(null, cb, null);
    }
    public void registerNetworkCallback(NetworkRequest req, NetworkCallback cb, Handler h) {
        register(null, cb, h);
    }
    // requestNetwork: the app asks for a network of a kind instead of watching the default
    // one. a4l has the host's one network and brings up no other, so the request is met when
    // that network is of a transport the request names (or it names none), at once or when it
    // becomes so. With a timeout the callback gets onUnavailable when it runs out first.
    public void requestNetwork(NetworkRequest req, NetworkCallback cb) {
        request(req, cb, null, 0);
    }
    public void requestNetwork(NetworkRequest req, NetworkCallback cb, Handler h) {
        request(req, cb, h, 0);
    }
    public void requestNetwork(NetworkRequest req, NetworkCallback cb, int timeoutMs) {
        request(req, cb, null, timeoutMs);
    }
    public void requestNetwork(NetworkRequest req, NetworkCallback cb, Handler h,
            int timeoutMs) {
        request(req, cb, h, timeoutMs);
    }
    // The best network for a request: of a4l's one network, that one when it matches.
    public void registerBestMatchingNetworkCallback(NetworkRequest req, NetworkCallback cb,
            Handler h) {
        request(req, cb, h, 0);
    }
    // The app's own finding on whether a network reaches the internet. Android re-checks the
    // network on it; the host daemon does its own checking, so there is nothing to pass on.
    public void reportNetworkConnectivity(Network network, boolean hasConnectivity) {}
    public void unregisterNetworkCallback(NetworkCallback cb) {
        for (Registration r : registrations) {
            if (r.cb != cb) continue;
            r.live = false;  // a change already posted is not told
            registrations.remove(r);
        }
    }

    // Default-network activity listener (chromium's NetworkActiveNotifier). a4l has one always-on
    // default network, so there is no idle/active transition to report — accept + drop.
    public interface OnNetworkActiveListener { void onNetworkActive(); }
    public void addDefaultNetworkActiveListener(OnNetworkActiveListener l) {}
    public void removeDefaultNetworkActiveListener(OnNetworkActiveListener l) {}
    public ProxyInfo getDefaultProxy() {
        final LinkProperties lp = getLinkProperties(getActiveNetwork());
        return lp == null ? null : lp.getHttpProxy();
    }

    public boolean isDefaultNetworkActive() { return getActiveNetwork() != null; }

    // a4l does not share the host's connection, so there is never tethering to stop.
    public boolean isTetheringSupported() { return false; }
    public void stopTethering(int type) {}

    // The current state is told before this returns: androidx WorkManager's tracker reads it
    // here to seed its constraint state.
    private static Registration register(NetworkRequest req, NetworkCallback cb, Handler h) {
        if (cb == null) throw new IllegalArgumentException("null callback");
        final Registration r = new Registration(cb, req, h != null ? h : defaultHandler());
        synchronized (registrations) {
            for (Registration old : registrations) {
                if (old.cb == cb) return old;
            }
            registrations.add(r);
        }
        r.tell();
        return r;
    }

    private static void request(NetworkRequest req, NetworkCallback cb, Handler h, int timeoutMs) {
        if (req == null || cb == null) {
            throw new IllegalArgumentException("null request or callback");
        }
        final Registration r = register(req, cb, h);
        if (timeoutMs > 0) {
            r.handler.postDelayed(
                    new Runnable() { @Override public void run() { r.expire(); } }, timeoutMs);
        }
    }

    // A request that names transports is met by a network on any one of them.
    private static boolean matches(NetworkRequest req, NetworkCapabilities have) {
        boolean named = false;
        for (int t = 0; t < 32; t++) {
            if (!req.hasTransport(t)) continue;
            if (have.hasTransport(t)) return true;
            named = true;
        }
        return !named;
    }

    private static int legacyType(int transport) {  // packed transport → TYPE_*
        switch (transport) {
            case 1: return TYPE_WIFI;
            case 2: return TYPE_ETHERNET;
            case 3: return TYPE_MOBILE;
            default: return TYPE_ETHERNET;
        }
    }

    // Concrete (empty) callback apps subclass; a4l invokes the overrides it delivers.
    public static class NetworkCallback {
        public NetworkCallback() {}
        public NetworkCallback(int flags) {}
        public void onAvailable(Network network) {}
        public void onLosing(Network network, int maxMsToLive) {}
        public void onLost(Network network) {}
        public void onUnavailable() {}
        public void onCapabilitiesChanged(Network network, NetworkCapabilities caps) {}
        public void onLinkPropertiesChanged(Network network, LinkProperties linkProperties) {}
        public void onBlockedStatusChanged(Network network, boolean blocked) {}
    }

    // Packed connectivity snapshot from svc/net: bit0 connected, bit1 validated,
    // bit2 metered, bits3-5 transport (0 none,1 wifi,2 eth,3 cellular).
    private static native int nGetState();

    /** Every type Android has had; which of them the host has is another matter. */
    public static boolean isNetworkTypeValid(int networkType) {
        return networkType >= 0 && networkType <= 18;
    }
    public void setNetworkPreference(int preference) {}
    public int getNetworkPreference() { return TYPE_WIFI; }
    public boolean getBackgroundDataSetting() { return true; }
    public void reportBadNetwork(Network network) {}
    public boolean requestBandwidthUpdate(Network network) { return false; }
    /** The one network: 0 for none of the MULTIPATH_PREFERENCE values where it is metered. */
    public int getMultipathPreference(Network network) { return isActiveNetworkMetered() ? 0 : 7; }
    public byte[] getNetworkWatchlistConfigHash() { return null; }
    /** Only a VPN app is told who owns a connection. */
    public int getConnectionOwnerUid(int protocol, java.net.InetSocketAddress local,
            java.net.InetSocketAddress remote) {
        return android.os.Process.INVALID_UID;
    }

    // The process is on the one network whether bound to it or not.
    private static volatile Network sBound;
    public boolean bindProcessToNetwork(Network network) {
        sBound = network;
        return true;
    }
    public Network getBoundNetworkForProcess() { return sBound; }
    public static boolean setProcessDefaultNetwork(Network network) {
        sBound = network;
        return true;
    }
    public static Network getProcessDefaultNetwork() { return sBound; }

    // Sent as a network that fits comes up, with the network and the request.
    private static final java.util.Map<android.app.PendingIntent, NetworkCallback> sIntents =
            new java.util.HashMap<>();
    private void watch(final NetworkRequest req, final android.app.PendingIntent operation,
            final boolean once) {
        if (req == null || operation == null)
            throw new IllegalArgumentException("null request or PendingIntent");
        final NetworkCallback cb = new NetworkCallback() {
            @Override public void onAvailable(Network network) {
                final android.content.Context c = android.app.ActivityThread.currentApplication();
                if (c == null) return;
                try {
                    operation.send(c, 0, new Intent()
                            .putExtra("android.net.extra.NETWORK", network)
                            .putExtra("android.net.extra.NETWORK_REQUEST", req));
                } catch (android.app.PendingIntent.CanceledException e) {
                    unregisterNetworkCallback(operation);
                }
                if (once) unregisterNetworkCallback(operation);
            }
        };
        synchronized (sIntents) {
            if (sIntents.containsKey(operation)) return;
            sIntents.put(operation, cb);
        }
        request(req, cb, null, 0);
    }
    public void requestNetwork(NetworkRequest req, android.app.PendingIntent operation) {
        watch(req, operation, true);
    }
    public void registerNetworkCallback(NetworkRequest req,
            android.app.PendingIntent operation) {
        watch(req, operation, false);
    }
    public void unregisterNetworkCallback(android.app.PendingIntent operation) {
        final NetworkCallback cb;
        synchronized (sIntents) {
            cb = sIntents.remove(operation);
        }
        if (cb != null) unregisterNetworkCallback(cb);
    }
    public void releaseNetworkRequest(android.app.PendingIntent operation) {
        unregisterNetworkCallback(operation);
    }
}
