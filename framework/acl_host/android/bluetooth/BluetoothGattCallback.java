// SPDX-License-Identifier: Apache-2.0
// Provenance: android.bluetooth public API as the Bluetooth module lists it (AOSP
// packages/modules/Bluetooth/framework/api/current.txt, Apache-2.0) and as the Android SDK
// documents it. Clean-room boot-classpath shim: the real class lives in an apex module that
// a4l does not load. No GPL-3.0 sources. See docs/bluetooth-scope.md.
package android.bluetooth;

/**
 * What a GATT client is told. The calls that carry the value (API 33) pass it on to the older
 * ones by default, having set it on the attribute, as Android's do.
 */
public abstract class BluetoothGattCallback {
    public BluetoothGattCallback() {}
    public void onPhyUpdate(BluetoothGatt gatt, int txPhy, int rxPhy, int status) {}
    public void onPhyRead(BluetoothGatt gatt, int txPhy, int rxPhy, int status) {}
    public void onConnectionStateChange(BluetoothGatt gatt, int status, int newState) {}
    public void onServicesDiscovered(BluetoothGatt gatt, int status) {}
    @Deprecated
    public void onCharacteristicRead(BluetoothGatt gatt,
            BluetoothGattCharacteristic characteristic, int status) {}
    public void onCharacteristicRead(BluetoothGatt gatt,
            BluetoothGattCharacteristic characteristic, byte[] value, int status) {
        characteristic.setValue(value);
        onCharacteristicRead(gatt, characteristic, status);
    }
    public void onCharacteristicWrite(BluetoothGatt gatt,
            BluetoothGattCharacteristic characteristic, int status) {}
    @Deprecated
    public void onCharacteristicChanged(BluetoothGatt gatt,
            BluetoothGattCharacteristic characteristic) {}
    public void onCharacteristicChanged(BluetoothGatt gatt,
            BluetoothGattCharacteristic characteristic, byte[] value) {
        characteristic.setValue(value);
        onCharacteristicChanged(gatt, characteristic);
    }
    @Deprecated
    public void onDescriptorRead(BluetoothGatt gatt, BluetoothGattDescriptor descriptor,
            int status) {}
    public void onDescriptorRead(BluetoothGatt gatt, BluetoothGattDescriptor descriptor,
            int status, byte[] value) {
        descriptor.setValue(value);
        onDescriptorRead(gatt, descriptor, status);
    }
    public void onDescriptorWrite(BluetoothGatt gatt, BluetoothGattDescriptor descriptor,
            int status) {}
    public void onReliableWriteCompleted(BluetoothGatt gatt, int status) {}
    public void onReadRemoteRssi(BluetoothGatt gatt, int rssi, int status) {}
    public void onMtuChanged(BluetoothGatt gatt, int mtu, int status) {}
    public void onServiceChanged(BluetoothGatt gatt) {}
}
