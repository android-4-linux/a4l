// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture. No GPL-3.0 sources.
//
// An app that watches the network in each way there is, and logs what it is told and on
// which thread, for run_net_changes_test.py.
package com.acl.netchanges;

import android.app.Activity;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.net.ConnectivityManager;
import android.net.LinkProperties;
import android.net.Network;
import android.net.NetworkCapabilities;
import android.net.NetworkInfo;
import android.net.NetworkRequest;
import android.os.Bundle;
import android.os.Handler;
import android.os.HandlerThread;
import android.util.Log;

public class Main extends Activity {
    private static void say(String what) {
        Log.i("acl.net", "NET: " + what + " @" + Thread.currentThread().getName());
    }

    private static String kind(NetworkCapabilities c) {
        return c.hasTransport(NetworkCapabilities.TRANSPORT_WIFI) ? "wifi"
                : c.hasTransport(NetworkCapabilities.TRANSPORT_ETHERNET) ? "ethernet" : "other";
    }

    private static final class Watch extends ConnectivityManager.NetworkCallback {
        private final String name;
        Watch(String name) { this.name = name; }
        @Override public void onAvailable(Network n) { say(name + " available"); }
        @Override public void onLost(Network n) { say(name + " lost"); }
        @Override public void onUnavailable() { say(name + " unavailable"); }
        @Override public void onCapabilitiesChanged(Network n, NetworkCapabilities c) {
            say(name + " capabilities " + kind(c));
        }
        @Override public void onLinkPropertiesChanged(Network n, LinkProperties l) {
            say(name + " link");
        }
    }

    private ConnectivityManager manager() {
        return (ConnectivityManager) getSystemService(CONNECTIVITY_SERVICE);
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        registerReceiver(new BroadcastReceiver() {
            @Override public void onReceive(Context context, Intent i) {
                final NetworkInfo info =
                        i.getParcelableExtra(ConnectivityManager.EXTRA_NETWORK_INFO);
                say("broadcast connected=" + info.isConnected() + " type=" + info.getType()
                        + " none=" + i.getBooleanExtra(
                                ConnectivityManager.EXTRA_NO_CONNECTIVITY, false));
            }
        }, new IntentFilter(ConnectivityManager.CONNECTIVITY_ACTION));

        final HandlerThread own = new HandlerThread("app-net");
        own.start();
        final Handler handler = new Handler(own.getLooper());
        final NetworkRequest wifi = new NetworkRequest.Builder()
                .addTransportType(NetworkCapabilities.TRANSPORT_WIFI).build();

        manager().registerDefaultNetworkCallback(new Watch("plain"));
        manager().registerDefaultNetworkCallback(new Watch("own"), handler);
        manager().requestNetwork(wifi, new Watch("request"));
        manager().requestNetwork(wifi, new Watch("patient"), handler, 120000);
        manager().requestNetwork(wifi, new Watch("hasty"), handler, 200);
        // Taken back through another ConnectivityManager than it was given to.
        final Watch gone = new Watch("gone");
        manager().registerDefaultNetworkCallback(gone);
        manager().unregisterNetworkCallback(gone);
        // One whose first call takes it back hears no second.
        manager().registerDefaultNetworkCallback(new ConnectivityManager.NetworkCallback() {
            @Override public void onAvailable(Network n) {
                say("once available");
                manager().unregisterNetworkCallback(this);
            }
            @Override public void onCapabilitiesChanged(Network n, NetworkCapabilities c) {
                say("once capabilities");
            }
        }, handler);
        say("ready");
    }
}
