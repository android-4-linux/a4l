// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture. No GPL-3.0 sources.
//
// An app that logs what it is told of the phone, and what it reads when it is told, for
// run_modem_app_test.py.
package com.acl.modem;

import android.app.Activity;
import android.os.Bundle;
import android.telephony.ServiceState;
import android.telephony.SignalStrength;
import android.telephony.SubscriptionInfo;
import android.telephony.SubscriptionManager;
import android.telephony.TelephonyCallback;
import android.telephony.TelephonyManager;
import android.util.Log;
import java.util.List;

public class Main extends Activity {
    private TelephonyManager phone;
    private SubscriptionManager subs;
    // Kept here: Android holds a callback weakly.
    private final TelephonyCallback watch = new Watch();

    private static void say(String what) { Log.i("acl.modem", "PHONE: " + what); }

    private final class Watch extends TelephonyCallback implements
            TelephonyCallback.ServiceStateListener, TelephonyCallback.SignalStrengthsListener,
            TelephonyCallback.DataConnectionStateListener, TelephonyCallback.CallStateListener {
        @Override public void onServiceStateChanged(ServiceState s) {
            say("told service=" + s.getState() + " roaming=" + s.getRoaming()
                    + " operator=" + s.getOperatorNumeric() + "/" + s.getOperatorAlphaLong());
            read();
        }
        @Override public void onSignalStrengthsChanged(SignalStrength s) {
            say("told signal level=" + s.getLevel());
            read();
        }
        @Override public void onDataConnectionStateChanged(int state, int type) {
            say("told data=" + state + " type=" + type);
            read();
        }
        @Override public void onCallStateChanged(int state) { say("told call=" + state); }
    }

    // TelephonyManager.getSimApplicationState is no part of the SDK; Google's apps call it.
    private String applicationState() {
        try {
            return String.valueOf(TelephonyManager.class.getMethod("getSimApplicationState")
                    .invoke(phone));
        } catch (ReflectiveOperationException e) {
            return e.getClass().getSimpleName();
        }
    }

    // SubscriptionManager.getPhoneNumber: never null where there is a subscription service.
    private String number() {
        try {
            final String n = subs.getPhoneNumber(1);
            return n == null ? "null" : n.isEmpty() ? "empty" : "given";
        } catch (RuntimeException e) {
            return e.getClass().getSimpleName();
        }
    }

    // Whether the subscription's carrier config is the one of an identified carrier.
    private String carrier() {
        final android.telephony.CarrierConfigManager config =
                getSystemService(android.telephony.CarrierConfigManager.class);
        if (config == null) return "none";
        final android.os.PersistableBundle b = config.getConfigForSubId(1);
        return b == null ? "null" : android.telephony.CarrierConfigManager
                .isConfigForIdentifiedCarrier(b) + "/" + b.getInt("maxMessageSize");
    }

    private void read() {
        final List<SubscriptionInfo> list = subs.getActiveSubscriptionInfoList();
        final SignalStrength signal = phone.getSignalStrength();
        final SubscriptionInfo sub = list == null || list.isEmpty() ? null : list.get(0);
        say("read feature=" + getPackageManager().hasSystemFeature("android.hardware.telephony")
                + " phone=" + phone.getPhoneType() + " sim=" + phone.getSimState()
                + "/" + applicationState()
                + " card=" + phone.hasIccCard()
                + " sim-operator=" + phone.getSimOperator() + "/" + phone.getSimOperatorName()
                + " network=" + phone.getNetworkOperator() + "/" + phone.getNetworkOperatorName()
                + "/" + phone.getNetworkCountryIso()
                + " roaming=" + phone.isNetworkRoaming() + " type=" + phone.getDataNetworkType()
                + " data=" + phone.getDataState() + " enabled=" + phone.isDataEnabled()
                + " level=" + (signal == null ? "none" : "" + signal.getLevel())
                + " carrier=" + carrier() + " number=" + number()
                + " sub=" + (sub == null ? "none" : sub.getSubscriptionId() + "/"
                        + sub.getMccString() + "/" + sub.getMncString() + "/"
                        + sub.getCarrierName()));
    }

    private static String shown(String s) { return s == null || s.isEmpty() ? "nothing" : s; }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        phone = getSystemService(TelephonyManager.class);
        subs = getSystemService(SubscriptionManager.class);
        read();
        phone.registerTelephonyCallback(getMainExecutor(), watch);
        // One taken back before anything happens is told nothing.
        final TelephonyCallback gone = new Gone();
        phone.registerTelephonyCallback(getMainExecutor(), gone);
        phone.unregisterTelephonyCallback(gone);
        subs.addOnSubscriptionsChangedListener(getMainExecutor(),
                new SubscriptionManager.OnSubscriptionsChangedListener() {
                    @Override public void onSubscriptionsChanged() {
                        say("told subscriptions");
                        say("identity " + shown(phone.getImei()) + " "
                                + shown(phone.getLine1Number()) + " "
                                + shown(phone.getSubscriberId()) + " "
                                + shown(phone.getSimSerialNumber()));
                        read();
                    }
                });
        say("ready");
    }

    private static final class Gone extends TelephonyCallback
            implements TelephonyCallback.ServiceStateListener {
        @Override public void onServiceStateChanged(ServiceState s) {
            say("told one that was taken back");
        }
    }
}
