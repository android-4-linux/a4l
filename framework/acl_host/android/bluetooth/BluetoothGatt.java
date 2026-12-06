// SPDX-License-Identifier: Apache-2.0
// Provenance: android.bluetooth public API as the Bluetooth module lists it (AOSP
// packages/modules/Bluetooth/framework/api/current.txt, Apache-2.0) and as the Android SDK
// documents it. Clean-room boot-classpath shim: the real class lives in an apex module that
// a4l does not load. No GPL-3.0 sources. See docs/bluetooth-scope.md.
package android.bluetooth;

import java.util.ArrayList;
import java.util.List;
import java.util.UUID;

/**
 * A GATT client's link to a remote device, as BluetoothDevice.connectGatt returns it.
 *
 * <p>a4l does not connect to LE devices yet: nothing behind this talks to the host's Bluetooth
 * daemon. A connection attempt is reported to the callback as failed
 * (onConnectionStateChange with GATT_FAILURE and STATE_DISCONNECTED), which is what an app is
 * told on Android when a device cannot be reached, and every operation answers that it was
 * not started.
 */
public final class BluetoothGatt implements BluetoothProfile {
    public static final int GATT_SUCCESS = 0;
    public static final int GATT_READ_NOT_PERMITTED = 0x2;
    public static final int GATT_WRITE_NOT_PERMITTED = 0x3;
    public static final int GATT_INSUFFICIENT_AUTHENTICATION = 0x5;
    public static final int GATT_REQUEST_NOT_SUPPORTED = 0x6;
    public static final int GATT_INVALID_OFFSET = 0x7;
    public static final int GATT_INSUFFICIENT_AUTHORIZATION = 0x8;
    public static final int GATT_INVALID_ATTRIBUTE_LENGTH = 0xd;
    public static final int GATT_INSUFFICIENT_ENCRYPTION = 0xf;
    public static final int GATT_CONNECTION_CONGESTED = 0x8f;
    public static final int GATT_FAILURE = 0x101;
    public static final int CONNECTION_PRIORITY_BALANCED = 0;
    public static final int CONNECTION_PRIORITY_HIGH = 1;
    public static final int CONNECTION_PRIORITY_LOW_POWER = 2;

    private final BluetoothDevice mDevice;
    private final BluetoothGattCallback mCallback;
    private final android.os.Handler mHandler;
    private volatile boolean mClosed;

    BluetoothGatt(BluetoothDevice device, BluetoothGattCallback callback,
            android.os.Handler handler) {
        mDevice = device;
        mCallback = callback;
        mHandler = handler != null ? handler
                : new android.os.Handler(android.os.Looper.getMainLooper());
    }

    // Tell the callback the attempt failed, on its handler, after the caller has the object.
    void reportUnreachable() {
        if (mCallback == null) return;
        mHandler.post(new Runnable() {
            @Override public void run() {
                if (!mClosed) {
                    mCallback.onConnectionStateChange(BluetoothGatt.this, GATT_FAILURE,
                            BluetoothProfile.STATE_DISCONNECTED);
                }
            }
        });
    }

    public void close() { mClosed = true; }
    public void disconnect() {}
    public boolean connect() {
        if (mClosed) return false;
        reportUnreachable();
        return true;
    }
    public BluetoothDevice getDevice() { return mDevice; }
    public boolean discoverServices() { return false; }
    public List<BluetoothGattService> getServices() { return new ArrayList<>(); }
    public BluetoothGattService getService(UUID uuid) { return null; }
    public boolean readCharacteristic(BluetoothGattCharacteristic characteristic) {
        return false;
    }
    @Deprecated public boolean writeCharacteristic(BluetoothGattCharacteristic characteristic) {
        return false;
    }
    public int writeCharacteristic(BluetoothGattCharacteristic characteristic, byte[] value,
            int writeType) {
        return BluetoothStatusCodes.ERROR_PROFILE_SERVICE_NOT_BOUND;
    }
    public boolean readDescriptor(BluetoothGattDescriptor descriptor) { return false; }
    @Deprecated public boolean writeDescriptor(BluetoothGattDescriptor descriptor) {
        return false;
    }
    public int writeDescriptor(BluetoothGattDescriptor descriptor, byte[] value) {
        return BluetoothStatusCodes.ERROR_PROFILE_SERVICE_NOT_BOUND;
    }
    public boolean setCharacteristicNotification(BluetoothGattCharacteristic characteristic,
            boolean enable) {
        return false;
    }
    public boolean beginReliableWrite() { return false; }
    public boolean executeReliableWrite() { return false; }
    public void abortReliableWrite() {}
    @Deprecated public void abortReliableWrite(BluetoothDevice device) {}
    public boolean readRemoteRssi() { return false; }
    public boolean requestMtu(int mtu) { return false; }
    public boolean requestConnectionPriority(int connectionPriority) { return false; }
    public void setPreferredPhy(int txPhy, int rxPhy, int phyOptions) {}
    public void readPhy() {}

    // BluetoothProfile's own queries are not for a GATT link; BluetoothManager answers them.
    @Deprecated @Override public int getConnectionState(BluetoothDevice device) {
        throw new UnsupportedOperationException("Use BluetoothManager#getConnectionState instead.");
    }
    @Deprecated @Override public List<BluetoothDevice> getConnectedDevices() {
        throw new UnsupportedOperationException("Use BluetoothManager#getConnectedDevices instead.");
    }
    @Deprecated @Override public List<BluetoothDevice> getDevicesMatchingConnectionStates(
            int[] states) {
        throw new UnsupportedOperationException(
                "Use BluetoothManager#getDevicesMatchingConnectionStates instead.");
    }
}
