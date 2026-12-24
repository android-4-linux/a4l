// SPDX-License-Identifier: Apache-2.0
// Provenance: a4l native seam to svc/modem (ModemManager). No GPL-3.0 sources.
package org.acl.internal;

import java.nio.charset.StandardCharsets;
import java.util.Arrays;

/** The host's modem, as svc/modem last heard of it from ModemManager. */
final class ModemBridge {
    private ModemBridge() {}

    /** One snapshot, in Android's own constants. */
    static final class State {
        // n_state() in modem_jni.cpp fills both, in this order.
        private final int[] n = new int[8];
        private final byte[][] text = new byte[4][];

        boolean present() { return n[0] != 0; }
        int sim() { return n[1]; }          // TelephonyManager.SIM_STATE_*
        int service() { return n[2]; }      // ServiceState.STATE_*
        boolean roaming() { return n[3] != 0; }
        int networkType() { return n[4]; }  // TelephonyManager.NETWORK_TYPE_*
        int signalPercent() { return n[5]; }
        int data() { return n[6]; }         // TelephonyManager.DATA_*
        int call() { return n[7]; }         // TelephonyManager.CALL_STATE_*
        String networkOperator() { return string(0); }  // MCC and MNC
        String networkOperatorName() { return string(1); }
        String simOperator() { return string(2); }
        String simOperatorName() { return string(3); }

        private String string(int i) {
            return text[i] == null ? "" : new String(text[i], StandardCharsets.UTF_8);
        }

        @Override public boolean equals(Object o) {
            return o instanceof State && Arrays.equals(n, ((State) o).n)
                    && Arrays.deepEquals(text, ((State) o).text);
        }
        @Override public int hashCode() { return Arrays.hashCode(n); }
    }

    // Bound by svc/modem (register_modem_natives).
    private static native void nState(int[] n, byte[][] text);

    /** The last known state; does not wait for ModemManager after the first call. */
    static State state() {
        final State s = new State();
        try {
            nState(s.n, s.text);
        } catch (UnsatisfiedLinkError e) {
            return new State();  // native not registered: no modem
        }
        return s;
    }

    private static native byte[] nRingingNumber();

    /**
     * The number of the call that rings, or "". Asks ModemManager and waits; only for an app
     * that may have it.
     */
    static String ringingNumber() {
        try {
            final byte[] n = nRingingNumber();
            return n == null ? "" : new String(n, StandardCharsets.UTF_8);
        } catch (UnsatisfiedLinkError e) {
            return "";  // native not registered: no modem
        }
    }

    private static native byte[] nSimIdentifier();

    /**
     * The SIM's ICCID, or "". Asks ModemManager and waits; only for an app that may have it.
     */
    static String simIdentifier() {
        try {
            final byte[] n = nSimIdentifier();
            return n == null ? "" : new String(n, StandardCharsets.UTF_8);
        } catch (UnsatisfiedLinkError e) {
            return "";  // native not registered: no modem
        }
    }

    private static native boolean nStartCall(byte[] number, byte[] label);
    private static native boolean nEndCall();

    /** Starts the process that makes the call and keeps it; false where it was not. */
    static boolean startCall(String number, String label) {
        try {
            return nStartCall(number.getBytes(StandardCharsets.UTF_8),
                    label.getBytes(StandardCharsets.UTF_8));
        } catch (UnsatisfiedLinkError e) {
            return false;  // native not registered
        }
    }

    /** Ends the call this process made; false where there is none. */
    static boolean endCall() {
        try {
            return nEndCall();
        } catch (UnsatisfiedLinkError e) {
            return false;
        }
    }

    private static native void nListenSms();

    /** Have received SMS given to HostSms from now on. Waits for ModemManager. */
    static void listenSms() {
        try {
            nListenSms();
        } catch (UnsatisfiedLinkError e) {
            // native not registered: no modem
        }
    }

    private static native byte[][] nStoredSms(int limit);

    /**
     * The received SMS the modem holds, the first {@code limit}: for each its sender, its text
     * and when the network took it (ISO 8601). Waits for ModemManager. The caller has made
     * sure that the app may read SMS.
     */
    static String[][] storedSms(int limit) {
        final byte[][] flat;
        try {
            flat = nStoredSms(limit);
        } catch (UnsatisfiedLinkError e) {
            return new String[0][];  // native not registered: no modem
        }
        if (flat == null) return new String[0][];
        final String[][] out = new String[flat.length / 3][3];
        for (int i = 0; i < out.length; i++) {
            for (int j = 0; j < 3; j++) {
                out[i][j] = new String(flat[i * 3 + j], StandardCharsets.UTF_8);
            }
        }
        return out;
    }

    static final int SMS_SENT = 0, SMS_FAILED = 1, SMS_NO_MODEM = 2;

    private static native int nSendSms(byte[] number, byte[] text, byte[] smsc, int reportId);

    /**
     * Sends an SMS and waits for the network to take it. {@code reportId}, if not 0, asks for
     * a report on its delivery, which comes to SmsSender.report. SMS_SENT or why not.
     */
    static int sendSms(String number, String text, String smsc, int reportId) {
        try {
            return nSendSms(number.getBytes(StandardCharsets.UTF_8),
                    text.getBytes(StandardCharsets.UTF_8),
                    smsc.getBytes(StandardCharsets.UTF_8), reportId);
        } catch (UnsatisfiedLinkError e) {
            return SMS_NO_MODEM;  // native not registered
        }
    }

    private static void smsReport(int id, byte[] number, byte[] time, byte[] discharge,
            int reference, int status) {
        SmsSender.report(id, new String(number, StandardCharsets.UTF_8),
                new String(time, StandardCharsets.UTF_8),
                new String(discharge, StandardCharsets.UTF_8), reference, status);
    }

    // These are called by svc/modem on its own thread.
    private static void changed() {
        HostTelephony.changed();
    }

    private static boolean smsWanted() { return HostSms.allowed(); }

    private static void sms(byte[] number, byte[] text, byte[] time) {
        HostSms.received(new String(number, StandardCharsets.UTF_8),
                new String(text, StandardCharsets.UTF_8),
                new String(time, StandardCharsets.UTF_8));
    }
}
