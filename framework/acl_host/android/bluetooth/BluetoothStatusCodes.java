// SPDX-License-Identifier: Apache-2.0
// Provenance: android.bluetooth public API as the Bluetooth module lists it (AOSP
// packages/modules/Bluetooth/framework/api/current.txt, Apache-2.0) and as the Android SDK
// documents it. Clean-room boot-classpath shim: the real class lives in an apex module that
// a4l does not load. No GPL-3.0 sources. See docs/bluetooth-scope.md.
package android.bluetooth;

/** Status codes the newer Bluetooth calls return. */
public final class BluetoothStatusCodes {
    private BluetoothStatusCodes() {}
    public static final int SUCCESS = 0;
    public static final int ERROR_BLUETOOTH_NOT_ENABLED = 1;
    public static final int ERROR_BLUETOOTH_NOT_ALLOWED = 2;
    public static final int ERROR_DEVICE_NOT_BONDED = 3;
    public static final int ERROR_MISSING_BLUETOOTH_CONNECT_PERMISSION = 6;
    public static final int ERROR_PROFILE_SERVICE_NOT_BOUND = 9;
    public static final int FEATURE_SUPPORTED = 10;
    public static final int FEATURE_NOT_SUPPORTED = 11;
    public static final int ERROR_GATT_WRITE_NOT_ALLOWED = 200;
    public static final int ERROR_GATT_WRITE_REQUEST_BUSY = 201;
    public static final int ERROR_UNKNOWN = Integer.MAX_VALUE;
}
