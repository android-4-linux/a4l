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
 * A GATT server, as BluetoothManager.openGattServer returns it.
 *
 * <p>a4l does not publish GATT services yet. The server takes no service (addService is
 * false) and no device ever connects to it.
 */
public final class BluetoothGattServer implements BluetoothProfile {
    BluetoothGattServer() {}

    public void close() {}
    public boolean connect(BluetoothDevice device, boolean autoConnect) { return false; }
    public void cancelConnection(BluetoothDevice device) {}
    public void setPreferredPhy(BluetoothDevice device, int txPhy, int rxPhy, int phyOptions) {}
    public void readPhy(BluetoothDevice device) {}
    public boolean sendResponse(BluetoothDevice device, int requestId, int status, int offset,
            byte[] value) {
        return false;
    }
    @Deprecated public boolean notifyCharacteristicChanged(BluetoothDevice device,
            BluetoothGattCharacteristic characteristic, boolean confirm) {
        return false;
    }
    public int notifyCharacteristicChanged(BluetoothDevice device,
            BluetoothGattCharacteristic characteristic, boolean confirm, byte[] value) {
        return BluetoothStatusCodes.ERROR_PROFILE_SERVICE_NOT_BOUND;
    }
    public boolean addService(BluetoothGattService service) { return false; }
    public boolean removeService(BluetoothGattService service) { return false; }
    public void clearServices() {}
    public List<BluetoothGattService> getServices() { return new ArrayList<>(); }
    public BluetoothGattService getService(UUID uuid) { return null; }

    @Override public int getConnectionState(BluetoothDevice device) {
        throw new UnsupportedOperationException("Use BluetoothManager#getConnectionState instead.");
    }
    @Override public List<BluetoothDevice> getConnectedDevices() {
        throw new UnsupportedOperationException("Use BluetoothManager#getConnectedDevices instead.");
    }
    @Override public List<BluetoothDevice> getDevicesMatchingConnectionStates(int[] states) {
        throw new UnsupportedOperationException(
                "Use BluetoothManager#getDevicesMatchingConnectionStates instead.");
    }
}
