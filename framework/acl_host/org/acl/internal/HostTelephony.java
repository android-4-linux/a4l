// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l, implementing AOSP's ITelephony, ISub and ITelephonyRegistry
// (Apache-2.0) as TelephonyManager, SubscriptionManager and TelephonyRegistryManager call
// them. No GPL-3.0 sources.
package org.acl.internal;

import android.os.IBinder;
import android.telephony.CellInfo;
import android.telephony.CellSignalStrengthCdma;
import android.telephony.CellSignalStrengthGsm;
import android.telephony.CellSignalStrengthLte;
import android.telephony.CellSignalStrengthNr;
import android.telephony.CellSignalStrengthTdscdma;
import android.telephony.CellSignalStrengthWcdma;
import android.telephony.NetworkRegistrationInfo;
import android.telephony.ServiceState;
import android.telephony.SignalStrength;
import android.telephony.SubscriptionInfo;
import android.telephony.SubscriptionManager;
import android.telephony.TelephonyCallback;
import android.telephony.TelephonyDisplayInfo;
import android.telephony.TelephonyManager;
import com.android.internal.telephony.IOnSubscriptionsChangedListener;
import com.android.internal.telephony.IPhoneStateListener;
import java.lang.reflect.InvocationHandler;
import java.lang.reflect.Proxy;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * The phone services, answered from the host's modem (ModemBridge): one SIM slot, and one
 * subscription while there is a SIM in it. With no modem the services are not published, and
 * TelephonyManager gives its own defaults.
 *
 * <p>SMS are in HostSms and SmsSender, and making a call in HostCalls. An app is told the
 * state of the modem's calls, and who calls if the user lets it know ({@code calls-read}); it
 * cannot take one yet. What identifies the owner (phone number, IMEI, the SIM's IMSI and
 * ICCID) is answered with nothing, and svc/modem does not read it; but for the SIM's ICCID,
 * which the app with the SMS role is given in its subscription, as on Android.
 */
final class HostTelephony {
    private HostTelephony() {}

    static final int SUB_ID = 1;  // Android counts subscriptions from 1
    private static final int NONE = SubscriptionManager.INVALID_SUBSCRIPTION_ID;

    /** The interface behind a ServiceManager name, or null: not a phone service, or no modem. */
    static String service(String name) {
        final String iface = "phone".equals(name) ? "com.android.internal.telephony.ITelephony"
                : "isub".equals(name) ? "com.android.internal.telephony.ISub" 
                : "isms".equals(name) ? "com.android.internal.telephony.ISms"
                : "carrier_config".equals(name)
                        ? "com.android.internal.telephony.ICarrierConfigLoader"
                : "telecom".equals(name) ? "com.android.internal.telecom.ITelecomService" : null;
        return iface != null && current().present() ? iface : null;
    }

    /** Whether the host has a modem. */
    static boolean present() { return current().present(); }

    // ── State ────────────────────────────────────────────────────────────────────────────

    private static ModemBridge.State sApplied;  // the one the properties below show

    // TelephonyManager reads the operators from system properties, after it has asked for the
    // subscription, so they are brought up to date here, where every question passes.
    private static synchronized ModemBridge.State current() {
        final ModemBridge.State s = ModemBridge.state();
        if (s.equals(sApplied) || (sApplied == null && !s.present())) return s;
        sApplied = s;
        set("gsm.operator.alpha", s.networkOperatorName());
        set("gsm.operator.numeric", s.networkOperator());
        set("gsm.operator.iso-country", country(s.networkOperator()));
        set("gsm.operator.isroaming", s.roaming() ? "true" : "false");
        set("gsm.sim.operator.alpha", s.simOperatorName());
        set("gsm.sim.operator.numeric", s.simOperator());
        set("gsm.sim.operator.iso-country", country(s.simOperator()));
        set("gsm.current.phone-type", Integer.toString(phoneType(s)));
        return s;
    }

    // The properties are lists, one entry for each SIM slot, so a comma in a name is escaped.
    private static void set(String key, String value) {
        try {
            android.os.SystemProperties.set(key,
                    value.replace("\\", "\\\\").replace(",", "\\,"));
        } catch (IllegalArgumentException e) {  // longer than a property can be
            android.os.SystemProperties.set(key, "");
        }
    }

    // The lower-case ISO code of the country an MCC and MNC belong to, or "".
    private static String country(String operator) {
        if (operator.length() < 3) return "";
        try {
            return (String) Class.forName("com.android.internal.telephony.MccTable")
                    .getMethod("countryCodeForMcc", String.class)
                    .invoke(null, operator.substring(0, 3));
        } catch (ReflectiveOperationException | LinkageError e) {
            android.util.Log.w("acl.telephony", "no country for an operator", e);
            return "";
        }
    }

    private static int phoneType(ModemBridge.State s) {
        return s.present() ? TelephonyManager.PHONE_TYPE_GSM : TelephonyManager.PHONE_TYPE_NONE;
    }

    // A locked SIM has its subscription too: the app is told SIM_STATE_PIN_REQUIRED by it.
    private static boolean active(ModemBridge.State s) {
        switch (s.sim()) {
            case TelephonyManager.SIM_STATE_PIN_REQUIRED:
            case TelephonyManager.SIM_STATE_PUK_REQUIRED:
            case TelephonyManager.SIM_STATE_NETWORK_LOCKED:
            case TelephonyManager.SIM_STATE_READY:
            case TelephonyManager.SIM_STATE_NOT_READY:
                return s.present();
            default:
                return false;
        }
    }

    private static boolean inService(ModemBridge.State s) {
        return s.service() == ServiceState.STATE_IN_SERVICE;
    }

    private static ServiceState serviceState(ModemBridge.State s) {
        final ServiceState out = new ServiceState();
        out.setStateOutOfService();
        if (s.service() == ServiceState.STATE_POWER_OFF) {
            out.setStateOff();
            return out;
        }
        out.setVoiceRegState(s.service());
        out.setDataRegState(s.service());
        out.setEmergencyOnly(s.service() == ServiceState.STATE_EMERGENCY_ONLY);
        if (!inService(s)) return out;
        out.setOperatorName(s.networkOperatorName(), s.networkOperatorName(),
                s.networkOperator());
        for (int domain : new int[] {NetworkRegistrationInfo.DOMAIN_CS,
                NetworkRegistrationInfo.DOMAIN_PS}) {
            out.addNetworkRegistrationInfo(new NetworkRegistrationInfo.Builder()
                    .setDomain(domain)
                    .setTransportType(
                            android.telephony.AccessNetworkConstants.TRANSPORT_TYPE_WWAN)
                    .setAccessNetworkTechnology(s.networkType())
                    .setRegistrationState(s.roaming()
                            ? NetworkRegistrationInfo.REGISTRATION_STATE_ROAMING
                            : NetworkRegistrationInfo.REGISTRATION_STATE_HOME)
                    .setRegisteredPlmn(s.networkOperator())
                    .build());
        }
        return out;
    }

    // ModemManager gives a percentage. The RSSI is the percentage's place in the range that
    // Android allows one. Android's level (the bars) is to be the percentage's quarter, as the
    // desktop's own indicator shows it: 1 below 25%, 2 from 25%, 3 from 50%, 4 from 75%. The
    // RSSI alone would give four bars from 39%. So the value Android takes the level from is
    // set to match: RSRP for LTE and RSCP for 3G, whose default thresholds are 10 dB apart
    // from -115 dBm, and for GSM the RSSI itself, whose thresholds are not evenly spaced.
    // 5G has no RSSI in Android; its signal is reported as LTE's.
    private static final int[] GSM_RSSI = {-107, -103, -97, -89, -51};

    private static SignalStrength signalStrength(ModemBridge.State s) {
        if (!inService(s) || s.signalPercent() <= 0) return new SignalStrength();
        final int pct = Math.min(100, s.signalPercent());
        final int dbm = -113 + Math.round(pct * 62 / 100f);
        final int byQuarter = -115 + Math.round(pct * 40 / 100f);
        final int q = Math.min(3, pct / 25);
        final int gsmDbm = GSM_RSSI[q]
                + Math.round((pct - q * 25) * (GSM_RSSI[q + 1] - GSM_RSSI[q]) / 25f);
        CellSignalStrengthGsm gsm = new CellSignalStrengthGsm();
        CellSignalStrengthWcdma wcdma = new CellSignalStrengthWcdma();
        CellSignalStrengthLte lte = new CellSignalStrengthLte();
        final int no = CellInfo.UNAVAILABLE;
        switch (s.networkType()) {
            case TelephonyManager.NETWORK_TYPE_LTE:
            case TelephonyManager.NETWORK_TYPE_NR:
                lte = new CellSignalStrengthLte(dbm, byQuarter, no, no, no, no);
                break;
            case TelephonyManager.NETWORK_TYPE_UMTS:
            case TelephonyManager.NETWORK_TYPE_HSDPA:
            case TelephonyManager.NETWORK_TYPE_HSUPA:
            case TelephonyManager.NETWORK_TYPE_HSPA:
            case TelephonyManager.NETWORK_TYPE_HSPAP:
                wcdma = new CellSignalStrengthWcdma(dbm, no, byQuarter, no);
                break;
            default:
                gsm = new CellSignalStrengthGsm(gsmDbm, no, no);
        }
        return new SignalStrength(new CellSignalStrengthCdma(), gsm, wcdma,
                new CellSignalStrengthTdscdma(), lte, new CellSignalStrengthNr());
    }

    // The SIM's ICCID for the app with the SMS role, and "" for every other, as Android gives
    // it to an app without the right to the device's identifiers: the role brings that right
    // there (its app-op read_device_identifiers), and a text message app tells SIMs apart by
    // it. Google Messages takes a SIM without one as no SIM. Asked of ModemManager once for a
    // state of the modem, and kept only in the process of the app that may have it.
    private static ModemBridge.State sIccidOf;
    private static String sIccid = "";

    private static synchronized String iccid(ModemBridge.State s) {
        if (!HostPermissions.roleHeld(HostPermissions.ROLE_SMS)) return "";
        if (!s.equals(sIccidOf) || sIccid.isEmpty()) {
            sIccidOf = s;
            sIccid = ModemBridge.simIdentifier();
        }
        return sIccid;
    }

    private static SubscriptionInfo subscription(ModemBridge.State s) {
        final String op = s.simOperator();
        final String name = s.simOperatorName();
        return new SubscriptionInfo(SUB_ID, iccid(s), 0, name, name,
                SubscriptionManager.NAME_SOURCE_CARRIER_ID, 0, "" /* number */,
                SubscriptionManager.DATA_ROAMING_DISABLE, null,
                op.length() < 5 ? "" : op.substring(0, 3), op.length() < 5 ? "" : op.substring(3),
                country(op), false, null, "");
    }

    // ── ITelephony and ISub ──────────────────────────────────────────────────────────────

    static Object newService(Class<?> iface) {
        if ("com.android.internal.telephony.ISms".equals(iface.getName()))
            return proxy(iface, (m, a) -> sms(m, a));
        if ("com.android.internal.telecom.ITelecomService".equals(iface.getName()))
            return proxy(iface, (m, a) -> telecom(m, a));
        if ("com.android.internal.telephony.ICarrierConfigLoader".equals(iface.getName()))
            return proxy(iface, (m, a) -> carrierConfig(m, a));
        return "com.android.internal.telephony.ISub".equals(iface.getName())
                ? proxy(iface, (m, a) -> sub(m, a)) : proxy(iface, (m, a) -> phone(m, a));
    }

    private interface Answer {
        /** The answer, or DEFAULT. */
        Object to(String method, Object[] args);
    }

    private static final Object DEFAULT = new Object();

    private static Object proxy(Class<?> iface, Answer answer) {
        // TelephonyManager keeps a service only when it can watch its binder for death.
        final IBinder binder = (IBinder) Proxy.newProxyInstance(iface.getClassLoader(),
                new Class<?>[] {IBinder.class}, identity((p, m, a) ->
                        HostBootstrap.defaultValue(m.getReturnType())));
        return Proxy.newProxyInstance(iface.getClassLoader(), new Class<?>[] {iface},
                identity((p, m, a) -> {
                    if ("asBinder".equals(m.getName())) return binder;
                    final Object got = answer.to(m.getName(), a);
                    return got != DEFAULT ? got : HostBootstrap.defaultValue(m.getReturnType());
                }));
    }

    // A proxy that is equal to itself alone.
    private static InvocationHandler identity(InvocationHandler rest) {
        return (p, m, a) -> {
            if (m.getDeclaringClass() != Object.class) return rest.invoke(p, m, a);
            switch (m.getName()) {
                case "equals": return p == a[0];
                case "hashCode": return System.identityHashCode(p);
                default: return "a4l telephony";
            }
        };
    }

    // ICarrierConfigLoader: Android's defaults for every carrier, as a4l has no file of what a
    // carrier changes in them. For the subscription of a SIM that has been read they are marked
    // as applied for an identified carrier, which is what Android says once it has looked the
    // carrier up, whether or not it found anything to change: an app that waits for that
    // (Google Messages) takes a subscription without it as not yet usable.
    private static Object carrierConfig(String method, Object[] a) {
        switch (method) {
            case "getConfigForSubId":
            case "getConfigForSubIdWithFeature": {
                needPhoneState(0);
                final ModemBridge.State s = current();
                final android.os.PersistableBundle config =
                        new android.os.PersistableBundle(
                                android.telephony.CarrierConfigManager.getDefaultConfig());
                if ((Integer) a[0] == SUB_ID && active(s)
                        && s.sim() == TelephonyManager.SIM_STATE_READY) {
                    config.putBoolean(android.telephony.CarrierConfigManager
                            .KEY_CARRIER_CONFIG_APPLIED_BOOL, true);
                }
                return config;
            }
            case "getDefaultCarrierServicePackageName":
                return "com.android.carrierconfig";
            default:
                return DEFAULT;
        }
    }

    // READ_PHONE_STATE, as Android asks for it: from apps made for Android `from` or later, a
    // SecurityException where the app does not have it. 0 for every app.
    private static void needPhoneState(int from) {
        if (HostPermissions.appTarget() >= from && !HostPermissions.appHas(android.Manifest.permission.READ_PHONE_STATE))
            throw new SecurityException("Need android.permission.READ_PHONE_STATE");
    }

    // ITelecomService: the state of the modem's calls. There is no account to place a call
    // with; what a method does not name here gets the default: no, none or nothing done.
    private static Object telecom(String method, Object[] a) {
        switch (method) {
            case "getCallState":
            case "getCallStateUsingPackage":
                needPhoneState(31);
                return current().call();
            case "isInCall":
            case "isInManagedCall":
                needPhoneState(0);
                return current().call() != TelephonyManager.CALL_STATE_IDLE;
            case "isRinging":
                needPhoneState(0);
                return current().call() == TelephonyManager.CALL_STATE_RINGING;
            case "placeCall":  // (address, extras, package, attribution)
                HostCalls.place((android.net.Uri) a[0]);
                return null;
            case "acceptRingingCall":  // (package)
            case "acceptRingingCallWithVideoState":
                HostCalls.answer();
                return null;
            case "endCall":  // one this process made, or answered
                return ModemBridge.endCall();
            case "getCallCapablePhoneAccounts":
            case "getSelfManagedPhoneAccounts":
            case "getOwnSelfManagedPhoneAccounts":
            case "getPhoneAccountsSupportingScheme":
            case "getPhoneAccountsForPackage":
            case "getAllPhoneAccounts":
            case "getAllPhoneAccountHandles":
                return android.content.pm.ParceledListSlice.emptyList();
            default:
                return DEFAULT;
        }
    }

    private static boolean sWatching;

    /** The app has a receiver for PHONE_STATE: have the modem's changes reported. */
    static synchronized void watchCalls() {
        if (sWatching) return;
        sWatching = true;
        // Asking once is enough, and may wait for ModemManager.
        final Thread t = new Thread(HostTelephony::present, "acl-calls");
        t.setDaemon(true);
        t.start();
    }

    /** The application was made: watch if its manifest has a receiver for PHONE_STATE here. */
    static void applicationCreated() {
        final android.content.Context c = HostBootstrap.sAppContext;
        if (c != null && !ManifestReceivers.receiversFor(new android.content.Intent(
                TelephonyManager.ACTION_PHONE_STATE_CHANGED).setPackage(c.getPackageName()))
                .isEmpty()) {
            watchCalls();
        }
    }

    // The number of the call that rings, for an app that the user lets know who calls.
    private static String caller(ModemBridge.State s) {
        final android.content.Context c = HostBootstrap.sAppContext;
        return s.call() == TelephonyManager.CALL_STATE_RINGING && c != null
                && HostPermissions.check(android.Manifest.permission.READ_CALL_LOG,
                        c.getPackageName()) == android.content.pm.PackageManager.PERMISSION_GRANTED
                ? ModemBridge.ringingNumber() : "";
    }

    private static int sCallTold = TelephonyManager.CALL_STATE_IDLE;  // the teller's only

    // PHONE_STATE, to this process: each of the app's processes hears of a call by itself.
    private static void broadcastCall(ModemBridge.State s) {
        final android.content.Context c = HostBootstrap.sAppContext;
        if (c == null || s.call() == sCallTold) return;
        sCallTold = s.call();
        // Only to an app with READ_PHONE_STATE, as on Android.
        if (!HostPermissions.appHas(android.Manifest.permission.READ_PHONE_STATE)) return;
        final android.content.Intent i = new android.content.Intent(
                TelephonyManager.ACTION_PHONE_STATE_CHANGED).setPackage(c.getPackageName());
        i.putExtra(TelephonyManager.EXTRA_STATE,
                s.call() == TelephonyManager.CALL_STATE_RINGING
                        ? TelephonyManager.EXTRA_STATE_RINGING
                        : s.call() == TelephonyManager.CALL_STATE_OFFHOOK
                                ? TelephonyManager.EXTRA_STATE_OFFHOOK
                                : TelephonyManager.EXTRA_STATE_IDLE);
        final String number = caller(s);
        if (!number.isEmpty()) i.putExtra(TelephonyManager.EXTRA_INCOMING_NUMBER, number);
        HostBootstrap.deliverBroadcast(i);
        ManifestReceivers.deliver(i);
    }

    // ISms. What a method does not name here gets the default: no, none or nothing done.
    private static Object sms(String method, Object[] a) {
        switch (method) {
            case "getPreferredSmsSubscription":
                return active(current()) ? SUB_ID : SubscriptionManager.INVALID_SUBSCRIPTION_ID;
            case "getCarrierConfigValuesForSubscriber":
                return new android.os.Bundle();
            // (subId, package, attribution, number, service center, text or texts, sent
            //  intent or intents, delivery intent or intents, ...)
            case "sendTextForSubscriber":
            case "sendTextForSubscriberWithOptions":
                SmsSender.send((String) a[3], (String) a[4],
                        java.util.Collections.singletonList((String) a[5]),
                        java.util.Collections.singletonList((android.app.PendingIntent) a[6]),
                        java.util.Collections.singletonList((android.app.PendingIntent) a[7]));
                return null;
            case "sendMultipartTextForSubscriber":
            case "sendMultipartTextForSubscriberWithOptions":
                SmsSender.send((String) a[3], (String) a[4], strings(a[5]), intents(a[6]),
                        intents(a[7]));
                return null;
            case "sendDataForSubscriber":  // (..., number, service center, port, data, sent, ...)
                SmsSender.cannotSendData((android.app.PendingIntent) a[7]);
                return null;
            default:
                return DEFAULT;
        }
    }

    @SuppressWarnings("unchecked")
    private static java.util.List<String> strings(Object list) {
        return (java.util.List<String>) list;
    }

    @SuppressWarnings("unchecked")
    private static java.util.List<android.app.PendingIntent> intents(Object list) {
        return list == null ? java.util.Collections.<android.app.PendingIntent>emptyList()
                : (java.util.List<android.app.PendingIntent>) list;
    }

    /** TelephonyManager.CALL_STATE_*, as the modem is now. */
    static int callNow() { return current().call(); }

    /** ServiceState.STATE_*, as the modem is now. */
    static int serviceNow() { return current().service(); }

    /** The country of the network the modem is on, or else of its SIM; "" for neither. */
    static String countryNow() {
        final ModemBridge.State s = current();
        final String there = country(s.networkOperator());
        return there.isEmpty() ? country(s.simOperator()) : there;
    }

    private static Object phone(String method, Object[] a) {
        final ModemBridge.State s = current();
        switch (method) {
            case "getCallState":
            case "getCallStateForSubscription":
                needPhoneState(31);
                return s.call();
            case "getActivePhoneType":
            case "getActivePhoneTypeForSlot":
                return phoneType(s);
            case "getNetworkTypeForSubscriber":
            case "getDataNetworkTypeForSubscriber":
            case "getVoiceNetworkTypeForSubscriber":
                needPhoneState(30);
                return s.networkType();
            case "getNetworkCountryIsoForPhone":
                return country(s.networkOperator());
            case "hasIccCard":
            case "hasIccCardUsingSlotIndex":
                return active(s);
            case "isRadioOn":
            case "isRadioOnWithFeature":
            case "isRadioOnForSubscriber":
            case "isRadioOnForSubscriberWithFeature":
                return s.present() && s.service() != ServiceState.STATE_POWER_OFF;
            case "getDataState":
            case "getDataStateForSubId":
                return s.data();
            // TelephonyManager.isDataEnabled asks by reason since Android 12. Whether the
            // user has mobile data switched on is the desktop's setting; what a4l knows
            // is whether the modem has a data connection.
            case "isDataEnabled":
            case "isUserDataEnabled":
            case "isDataEnabledForReason":
            case "isDataEnabledForApn":
            case "isDataConnectionAllowed":
                return s.data() == TelephonyManager.DATA_CONNECTED;
            case "getServiceStateForSubscriber":
                needPhoneState(0);
                return active(s) ? serviceState(s) : null;
            case "getSignalStrength":
                return active(s) ? signalStrength(s) : null;
            default:
                return DEFAULT;
        }
    }

    private static Object sub(String method, Object[] a) {
        final ModemBridge.State s = current();
        final boolean active = active(s);
        switch (method) {
            case "getDefaultSubId":
            case "getDefaultDataSubId":
            case "getDefaultVoiceSubId":
            case "getDefaultSmsSubId":
            case "getActiveDataSubscriptionId":
            case "getPreferredDataSubscriptionId":
                return active ? SUB_ID : NONE;
            case "getEnabledSubscriptionId":
                return active && (Integer) a[0] == 0 ? SUB_ID : NONE;
            case "getSlotIndex":
            case "getPhoneId":
                return active && (Integer) a[0] == SUB_ID ? 0 : -1;
            case "getSubId":
                return active && (Integer) a[0] == 0 ? new int[] {SUB_ID} : null;
            case "getActiveSubIdList":
                return active ? new int[] {SUB_ID} : new int[0];
            case "isActiveSubId":
            case "isSubscriptionEnabled":
                return active && (Integer) a[0] == SUB_ID;
            case "getSimStateForSlotIndex": {
                // With no subscription TelephonyManager asks of the default slot, not of 0.
                if ((Integer) a[0] != 0
                        && (Integer) a[0] != SubscriptionManager.DEFAULT_SIM_SLOT_INDEX) {
                    return TelephonyManager.SIM_STATE_UNKNOWN;
                }
                // Android's own state of a SIM it has read is LOADED, which getSimState gives
                // as READY and getSimApplicationState as it is. READY here would be NOT_READY
                // there, and an app that waits for LOADED (Google Messages) finds no SIM.
                // ModemManager has read the SIM before it says the modem is unlocked.
                return s.sim() == TelephonyManager.SIM_STATE_READY
                        ? TelephonyManager.SIM_STATE_LOADED : s.sim();
            }
            case "getAllSubInfoCount":
            case "getActiveSubInfoCount":
                return active ? 1 : 0;
            case "getActiveSubInfoCountMax":
                return 1;
            case "getAllSubInfoList":
            case "getActiveSubscriptionInfoList":
            case "getAvailableSubscriptionInfoList":
            case "getAccessibleSubscriptionInfoList": {
                // Without READ_PHONE_STATE Android lists only what the app is the carrier of.
                final List<SubscriptionInfo> all = new ArrayList<>();
                if (active && HostPermissions.appHas(android.Manifest.permission.READ_PHONE_STATE)) all.add(subscription(s));
                return all;
            }
            case "getOpportunisticSubscriptions":
            case "getSubscriptionsInGroup":
                return new ArrayList<SubscriptionInfo>();
            case "getPhoneNumber":
            case "getPhoneNumberFromFirstAvailableSource":
                // Never null on Android, and empty where no source has the number: a4l gives
                // none. Google Messages calls a method on the answer unchecked.
                needPhoneState(0);
                return "";
            case "getActiveSubscriptionInfo":
                needPhoneState(0);
                return active && (Integer) a[0] == SUB_ID ? subscription(s) : null;
            case "getActiveSubscriptionInfoForSimSlotIndex":
                needPhoneState(0);
                return active && (Integer) a[0] == 0 ? subscription(s) : null;
            default:
                return DEFAULT;
        }
    }

    // ── ITelephonyRegistry ───────────────────────────────────────────────────────────────

    // What an app asked to hear of, and the state it was last told.
    private static final class Listener {
        final IPhoneStateListener callback;
        final List<Integer> events = new ArrayList<>();
        ModemBridge.State told;
        Listener(IPhoneStateListener callback) { this.callback = callback; }
    }

    private static final Map<IBinder, Listener> sListeners = new LinkedHashMap<>();
    private static final Map<IBinder, IOnSubscriptionsChangedListener> sSubListeners =
            new LinkedHashMap<>();
    private static ModemBridge.State sSubTold;

    // One thread tells the listeners, so each hears the states in the order they came, with no
    // lock held: a listener may register or take back another from inside its call.
    private static ExecutorService sTeller;

    private static synchronized void tell(Runnable r) {
        if (sTeller == null) {
            sTeller = Executors.newSingleThreadExecutor(job -> {
                final Thread t = new Thread(job, "acl-telephony");
                t.setDaemon(true);
                return t;
            });
        }
        sTeller.execute(r);
    }

    static Object newRegistry(Class<?> iface) {
        return proxy(iface, (m, a) -> registry(m, a));
    }

    private static Object registry(String method, Object[] a) {
        switch (method) {
            case "listenWithEventList":
                listen((IPhoneStateListener) a[5], (int[]) a[6], (Boolean) a[7]);
                return null;
            case "addOnSubscriptionsChangedListener": {
                final IOnSubscriptionsChangedListener l = (IOnSubscriptionsChangedListener) a[2];
                synchronized (sSubListeners) { sSubListeners.put(l.asBinder(), l); }
                // As Android does: at once where there is something to tell, else when there is.
                if (current().present()) tell(() -> tellSubscriptions(l));
                return null;
            }
            case "removeOnSubscriptionsChangedListener":
                synchronized (sSubListeners) {
                    sSubListeners.remove(
                            ((IOnSubscriptionsChangedListener) a[1]).asBinder());
                }
                return null;
            default:
                return DEFAULT;
        }
    }

    private static void listen(IPhoneStateListener callback, int[] events, boolean now) {
        // TelephonyRegistry's rule: these need READ_PHONE_STATE, the call state from Android 12.
        for (int e : events) {
            switch (e) {
                case TelephonyCallback.EVENT_MESSAGE_WAITING_INDICATOR_CHANGED:
                case TelephonyCallback.EVENT_CALL_FORWARDING_INDICATOR_CHANGED:
                case TelephonyCallback.EVENT_EMERGENCY_NUMBER_LIST_CHANGED:
                    needPhoneState(0);
                    break;
                case TelephonyCallback.EVENT_CALL_STATE_CHANGED:
                case TelephonyCallback.EVENT_LEGACY_CALL_STATE_CHANGED:
                case TelephonyCallback.EVENT_ACTIVE_DATA_SUBSCRIPTION_ID_CHANGED:
                case TelephonyCallback.EVENT_CELL_INFO_CHANGED:
                    needPhoneState(31);
                    break;
                default:
                    break;
            }
        }
        final Listener l = new Listener(callback);
        for (int e : events) l.events.add(e);
        synchronized (sListeners) {
            if (events.length == 0) {
                sListeners.remove(callback.asBinder());
                return;
            }
            sListeners.put(callback.asBinder(), l);
        }
        // Asked even when not told now: svc/modem reports changes once it has been asked.
        if (current().present() && now) tell(() -> tell(l));
    }

    /** The modem changed. Called on svc/modem's thread. */
    static void changed() {
        tell(() -> {
            final List<Listener> all;
            synchronized (sListeners) { all = new ArrayList<>(sListeners.values()); }
            for (Listener l : all) tell(l);
            final ModemBridge.State s = current();
            broadcastCall(s);
            final boolean same = sSubTold != null && active(sSubTold) == active(s)
                    && sSubTold.sim() == s.sim()
                    && sSubTold.simOperator().equals(s.simOperator())
                    && sSubTold.simOperatorName().equals(s.simOperatorName());
            sSubTold = s;
            if (same) return;
            final List<IOnSubscriptionsChangedListener> subs;
            synchronized (sSubListeners) { subs = new ArrayList<>(sSubListeners.values()); }
            for (IOnSubscriptionsChangedListener l : subs) tellSubscriptions(l);
        });
    }

    private static void tellSubscriptions(IOnSubscriptionsChangedListener l) {
        synchronized (sSubListeners) {
            if (sSubListeners.get(l.asBinder()) != l) return;  // taken back meanwhile
        }
        try {
            l.onSubscriptionsChanged();
        } catch (Exception e) {
            failed(e);
        }
    }

    // What changed since the listener was last told; all of it the first time.
    private static void tell(Listener l) {
        synchronized (sListeners) {
            if (sListeners.get(l.callback.asBinder()) != l) return;  // taken back meanwhile
        }
        final ModemBridge.State s = current();
        final ModemBridge.State was = l.told;
        l.told = s;
        final boolean first = was == null;
        final boolean type = first || was.networkType() != s.networkType();
        final boolean service = type || was.service() != s.service()
                || was.roaming() != s.roaming()
                || !was.networkOperator().equals(s.networkOperator())
                || !was.networkOperatorName().equals(s.networkOperatorName());
        final boolean signal = type || inService(was) != inService(s)
                || was.signalPercent() != s.signalPercent();
        try {
            for (int event : l.events) {
                switch (event) {
                    case TelephonyCallback.EVENT_SERVICE_STATE_CHANGED:
                        if (service) l.callback.onServiceStateChanged(serviceState(s));
                        break;
                    case TelephonyCallback.EVENT_SIGNAL_STRENGTH_CHANGED:
                        if (signal) {
                            final int asu = signalStrength(s).getGsmSignalStrength();
                            l.callback.onSignalStrengthChanged(asu == 99 ? -1 : asu);
                        }
                        break;
                    case TelephonyCallback.EVENT_SIGNAL_STRENGTHS_CHANGED:
                    case TelephonyCallback.EVENT_ALWAYS_REPORTED_SIGNAL_STRENGTH_CHANGED:
                        if (signal) l.callback.onSignalStrengthsChanged(signalStrength(s));
                        break;
                    case TelephonyCallback.EVENT_DATA_CONNECTION_STATE_CHANGED:
                        if (type || was.data() != s.data())
                            l.callback.onDataConnectionStateChanged(s.data(), s.networkType());
                        break;
                    case TelephonyCallback.EVENT_DISPLAY_INFO_CHANGED:
                        if (type)
                            l.callback.onDisplayInfoChanged(new TelephonyDisplayInfo(
                                    s.networkType(),
                                    TelephonyDisplayInfo.OVERRIDE_NETWORK_TYPE_NONE));
                        break;
                    case TelephonyCallback.EVENT_ACTIVE_DATA_SUBSCRIPTION_ID_CHANGED:
                        if (first || active(was) != active(s))
                            l.callback.onActiveDataSubIdChanged(active(s) ? SUB_ID : NONE);
                        break;
                    case TelephonyCallback.EVENT_CALL_STATE_CHANGED:
                        if (first || was.call() != s.call())
                            l.callback.onCallStateChanged(s.call());
                        break;
                    case TelephonyCallback.EVENT_LEGACY_CALL_STATE_CHANGED:
                        if (first || was.call() != s.call())
                            l.callback.onLegacyCallStateChanged(s.call(), caller(s));
                        break;
                    default:
                        break;
                }
            }
        } catch (Exception e) {
            failed(e);
        }
    }

    private static void failed(Exception e) {
        android.util.Log.w("acl.telephony", "a phone listener failed", e);
    }
}
