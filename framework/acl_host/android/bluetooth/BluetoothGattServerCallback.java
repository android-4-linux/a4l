// SPDX-License-Identifier: Apache-2.0
// Provenance: android.bluetooth public API as the Bluetooth module lists it (AOSP
// packages/modules/Bluetooth/framework/api/current.txt, Apache-2.0) and as the Android SDK
// documents it. Clean-room boot-classpath shim: the real class lives in an apex module that
// a4l does not load. No GPL-3.0 sources. See docs/bluetooth-scope.md.
package android.bluetooth;

/** What a GATT server is told. */
public abstract class BluetoothGattServerCallback {
    public BluetoothGattServerCallback() {}
    public void onConnectionStateChange(BluetoothDevice device, int status, int newState) {}
    public void onServiceAdded(int status, BluetoothGattService service) {}
    public void onCharacteristicReadRequest(BluetoothDevice device, int requestId, int offset,
            BluetoothGattCharacteristic characteristic) {}
    public void onCharacteristicWriteRequest(BluetoothDevice device, int requestId,
            BluetoothGattCharacteristic characteristic, boolean preparedWrite,
            boolean responseNeeded, int offset, byte[] value) {}
    public void onDescriptorReadRequest(BluetoothDevice device, int requestId, int offset,
            BluetoothGattDescriptor descriptor) {}
    public void onDescriptorWriteRequest(BluetoothDevice device, int requestId,
            BluetoothGattDescriptor descriptor, boolean preparedWrite, boolean responseNeeded,
            int offset, byte[] value) {}
    public void onExecuteWrite(BluetoothDevice device, int requestId, boolean execute) {}
    public void onNotificationSent(BluetoothDevice device, int status) {}
    public void onMtuChanged(BluetoothDevice device, int mtu) {}
    public void onPhyUpdate(BluetoothDevice device, int txPhy, int rxPhy, int status) {}
    public void onPhyRead(BluetoothDevice device, int txPhy, int rxPhy, int status) {}
}
