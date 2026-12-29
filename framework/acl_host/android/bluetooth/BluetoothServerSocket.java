// SPDX-License-Identifier: Apache-2.0
// Provenance: clean-room android.bluetooth.BluetoothServerSocket; public type surface from AOSP android.jar (API 33) stubs
// (Apache-2.0). No GPL-3.0 sources.
package android.bluetooth;

/** A listening {@link BluetoothSocket}. BluetoothAdapter's listen calls fail, so none is made. */
public final class BluetoothServerSocket implements java.io.Closeable {
    private BluetoothServerSocket() {}

    public BluetoothSocket accept() throws java.io.IOException { return accept(-1); }
    public BluetoothSocket accept(int timeout) throws java.io.IOException {
        throw new java.io.IOException("a4l has no Bluetooth sockets");
    }
    public int getPsm() { return -1; }
    @Override public void close() {}
}
