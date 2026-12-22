// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test app; Android public API usage. No GPL-3.0 sources.
//
// A readout of what an app is told of the modem: operator, network, signal, data, call state.
// Built by tools/build-fixture-apk.py; what to look for is in docs/device-checks.md.
package com.acl.telinfo;

import android.app.Activity;
import android.content.Context;
import android.graphics.Color;
import android.net.ConnectivityManager;
import android.net.Network;
import android.net.NetworkCapabilities;
import android.os.Bundle;
import android.os.Handler;
import android.telephony.PhoneStateListener;
import android.telephony.ServiceState;
import android.telephony.SignalStrength;
import android.telephony.TelephonyManager;
import android.util.Log;
import android.widget.TextView;

// Shows what an app reads of the modem: operator, network type, signal, SIM, data and call
// state. No number, IMEI, IMSI or ICCID is asked for; a caller's number is not logged.
public class Main extends Activity {
    TextView view;
    TelephonyManager tm;
    String call = "idle", last = "";
    int level = -1;
    String service = "?";

    static void say(String what) { Log.i("acl", "TEL: " + what); }

    String one(String name, java.util.concurrent.Callable<Object> c) {
        try {
            return name + "=" + c.call();
        } catch (Throwable t) {
            return name + "=! " + t.getClass().getSimpleName();
        }
    }

    String transports() {
        try {
            final ConnectivityManager cm = getSystemService(ConnectivityManager.class);
            final Network n = cm.getActiveNetwork();
            if (n == null) return "none";
            final NetworkCapabilities c = cm.getNetworkCapabilities(n);
            if (c == null) return "?";
            return (c.hasTransport(NetworkCapabilities.TRANSPORT_WIFI) ? "wifi " : "")
                    + (c.hasTransport(NetworkCapabilities.TRANSPORT_CELLULAR) ? "cellular " : "")
                    + (c.hasTransport(NetworkCapabilities.TRANSPORT_ETHERNET) ? "ethernet " : "");
        } catch (Throwable t) {
            return "! " + t.getClass().getSimpleName();
        }
    }

    void refresh() {
        final String[] rows = {
            one("operator", () -> tm.getNetworkOperatorName()),
            one("operator-code", () -> tm.getNetworkOperator()),
            one("country", () -> tm.getNetworkCountryIso()),
            one("sim-state", () -> tm.getSimState()),
            one("sim-operator", () -> tm.getSimOperatorName()),
            one("phone-type", () -> tm.getPhoneType()),
            one("network-type", () -> tm.getDataNetworkType()),
            one("voice-type", () -> tm.getVoiceNetworkType()),
            one("roaming", () -> tm.isNetworkRoaming()),
            one("data-state", () -> tm.getDataState()),
            one("data-enabled", () -> tm.isDataEnabled()),
            one("call-state", () -> tm.getCallState()),
            "signal-level=" + level, "service=" + service, "call=" + call,
            "active-network=" + transports(),
        };
        final StringBuilder b = new StringBuilder(), line = new StringBuilder();
        for (String r : rows) { b.append(r).append('\n'); line.append(r).append("; "); }
        view.setText(b);
        if (!line.toString().equals(last)) {
            last = line.toString();
            say(last);
        }
    }

    void start() {
        tm.listen(new PhoneStateListener() {
            @Override public void onCallStateChanged(int state, String number) {
                call = (state == 1 ? "ringing" : state == 2 ? "offhook" : "idle")
                        + " number-length=" + (number == null ? -1 : number.length());
                say("call state " + call);
                refresh();
            }
            @Override public void onSignalStrengthsChanged(SignalStrength s) {
                level = s.getLevel();
                refresh();
            }
            @Override public void onServiceStateChanged(ServiceState s) {
                service = String.valueOf(s.getState());
                refresh();
            }
        }, PhoneStateListener.LISTEN_CALL_STATE | PhoneStateListener.LISTEN_SIGNAL_STRENGTHS
                | PhoneStateListener.LISTEN_SERVICE_STATE);
        final Handler h = new Handler(getMainLooper());
        h.post(new Runnable() {
            public void run() { refresh(); h.postDelayed(this, 2000); }
        });
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        view = new TextView(this);
        view.setTextSize(16);
        view.setTextColor(Color.WHITE);
        view.setBackgroundColor(0xFF203050);
        view.setPadding(40, 60, 40, 40);
        setContentView(view);
        tm = getSystemService(TelephonyManager.class);
        final int have = checkSelfPermission("android.permission.READ_PHONE_STATE");
        say("permission at start " + have);
        if (have == 0) start();
        else requestPermissions(new String[] {"android.permission.READ_PHONE_STATE"}, 1);
    }

    @Override public void onRequestPermissionsResult(int code, String[] names, int[] results) {
        final boolean ok = results.length > 0 && results[0] == 0;
        say("permission answer " + (ok ? "granted" : "refused"));
        start();  // refused: shows what an app without the permission gets
    }
}
