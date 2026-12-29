// SPDX-License-Identifier: Apache-2.0
// Provenance: clean-room android.bluetooth.BluetoothSocket; public type surface from AOSP android.jar (API 33) stubs
// (Apache-2.0). No GPL-3.0 sources.
package android.bluetooth;

/**
 * A serial connection to a Bluetooth device. a4l has GATT and A2DP and no such sockets:
 * connecting fails as it does with a device that is out of range.
 */
public final class BluetoothSocket implements java.io.Closeable {
    public static final int TYPE_RFCOMM = 1;
    public static final int TYPE_SCO = 2;
    public static final int TYPE_L2CAP = 3;

    private final BluetoothDevice device;
    private final int type;

    BluetoothSocket(BluetoothDevice device, int type) {
        this.device = device;
        this.type = type;
    }

    public BluetoothDevice getRemoteDevice() { return device; }
    public int getConnectionType() { return type; }
    public boolean isConnected() { return false; }
    public int getMaxTransmitPacketSize() { return 0; }
    public int getMaxReceivePacketSize() { return 0; }

    public void connect() throws java.io.IOException {
        org.acl.internal.BluetoothBridge.need("android.permission.BLUETOOTH_CONNECT");
        throw new java.io.IOException("a4l has no Bluetooth sockets");
    }
    public java.io.InputStream getInputStream() throws java.io.IOException {
        throw new java.io.IOException("socket not connected");
    }
    public java.io.OutputStream getOutputStream() throws java.io.IOException {
        throw new java.io.IOException("socket not connected");
    }
    @Override public void close() {}
}
