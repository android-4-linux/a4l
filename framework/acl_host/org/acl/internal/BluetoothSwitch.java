// SPDX-License-Identifier: Apache-2.0
// Provenance: Android SDK reference (BluetoothAdapter.ACTION_REQUEST_ENABLE). No GPL-3.0
// sources.
package org.acl.internal;

/**
 * An app's request to have Bluetooth turned on (BluetoothAdapter.ACTION_REQUEST_ENABLE).
 * Android shows the user a question of the system's and gives the app RESULT_OK once Bluetooth
 * is on, or RESULT_CANCELED. The question here is the desktop's permission dialog, asked each
 * time: the answer is about this once, and is not kept.
 */
final class BluetoothSwitch {
    private BluetoothSwitch() {}

    // Bound by svc/bluetooth (register_bt_natives).
    private static native boolean nTurnOn();

    static boolean isRequest(android.content.Intent intent) {
        return intent != null && android.bluetooth.BluetoothAdapter.ACTION_REQUEST_ENABLE.equals(
                intent.getAction());
    }

    /** Asks and turns it on. {@code done} gets whether it is on, on the main thread. */
    static void request(android.content.Context app, java.util.function.Consumer<Boolean> done) {
        final Thread asking = new Thread(() -> {
            final boolean on = turnOn(app);
            new android.os.Handler(android.os.Looper.getMainLooper()).post(() -> done.accept(on));
        }, "a4l-bluetooth-on");
        asking.setDaemon(true);
        asking.start();
    }

    // One question at a time: a second request waits, and has its answer if Bluetooth is on
    // by then.
    private static synchronized boolean turnOn(android.content.Context app) {
        if (isOn()) return true;
        if (!HostPermissions.mayBluetooth("android.permission.BLUETOOTH_CONNECT")) {
            android.util.Log.w("acl", "Bluetooth is not turned on: the app may not use it"
                    + " (BLUETOOTH_CONNECT)");
            return false;
        }
        if (!HostPermissions.askOnce("bluetooth-on", app, app.getPackageName())) {
            android.util.Log.i("acl", "Bluetooth stays off: the user did not allow it");
            return false;
        }
        boolean on = false;
        try {
            on = isOn() || nTurnOn();
        } catch (Throwable t) {
            // native not registered: no Bluetooth
        }
        android.util.Log.i("acl", on ? "Bluetooth is on, as the user allowed"
                : "Bluetooth could not be turned on");
        return on;
    }

    private static boolean isOn() {
        return BluetoothBridge.adapterState() == android.bluetooth.BluetoothAdapter.STATE_ON;
    }
}
