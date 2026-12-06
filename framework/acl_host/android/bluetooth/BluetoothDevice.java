// SPDX-License-Identifier: Apache-2.0
// Provenance: android.bluetooth.BluetoothDevice public surface (AOSP android.jar api-33
// stubs, Apache-2.0); backed by the a4l svc/bluetooth host BlueZ backend (org.bluez.Device1)
// via org.acl.internal.BluetoothBridge. Clean-room boot-classpath shim. No GPL-3.0 sources.
package android.bluetooth;

/** A remote device, keyed by address; properties resolve from the cached BlueZ Device1. */
public final class BluetoothDevice implements android.os.Parcelable {
    public static final int BOND_NONE = 10;
    public static final int BOND_BONDING = 11;
    public static final int BOND_BONDED = 12;

    public static final int DEVICE_TYPE_UNKNOWN = 0;
    public static final int DEVICE_TYPE_CLASSIC = 1;
    public static final int DEVICE_TYPE_LE = 2;
    public static final int DEVICE_TYPE_DUAL = 3;
    public static final int TRANSPORT_AUTO = 0;
    public static final int TRANSPORT_BREDR = 1;
    public static final int TRANSPORT_LE = 2;
    public static final int PHY_LE_1M = 1;
    public static final int PHY_LE_2M = 2;
    public static final int PHY_LE_CODED = 3;
    public static final int PHY_LE_1M_MASK = 1;
    public static final int PHY_LE_2M_MASK = 2;
    public static final int PHY_LE_CODED_MASK = 4;
    public static final int PHY_OPTION_NO_PREFERRED = 0;
    public static final int PHY_OPTION_S2 = 1;
    public static final int PHY_OPTION_S8 = 2;
    public static final int ADDRESS_TYPE_PUBLIC = 0;
    public static final int ADDRESS_TYPE_RANDOM = 1;
    public static final int ADDRESS_TYPE_UNKNOWN = 0xFFFF;

    public static final String ACTION_FOUND = "android.bluetooth.device.action.FOUND";
    public static final String ACTION_BOND_STATE_CHANGED = "android.bluetooth.device.action.BOND_STATE_CHANGED";
    public static final String ACTION_ACL_CONNECTED = "android.bluetooth.device.action.ACL_CONNECTED";
    public static final String ACTION_ACL_DISCONNECTED = "android.bluetooth.device.action.ACL_DISCONNECTED";
    public static final String EXTRA_DEVICE = "android.bluetooth.device.extra.DEVICE";
    public static final String EXTRA_NAME = "android.bluetooth.device.extra.NAME";
    public static final String EXTRA_BOND_STATE = "android.bluetooth.device.extra.BOND_STATE";

    private final String mAddress;

    BluetoothDevice(String address) { mAddress = address != null ? address : ""; }

    public String getAddress() { return mAddress; }
    public String getName() {
        String n = org.acl.internal.BluetoothBridge.deviceName(mAddress);
        return (n == null || n.isEmpty()) ? null : n;
    }
    public String getAlias() { return getName(); }
    public int getBondState() { return org.acl.internal.BluetoothBridge.deviceBondState(mAddress); }
    public int getType() { return DEVICE_TYPE_UNKNOWN; }
    public BluetoothClass getBluetoothClass() {
        return new BluetoothClass(org.acl.internal.BluetoothBridge.deviceClass(mAddress));
    }

    public android.os.ParcelUuid[] getUuids() { return null; }
    public boolean fetchUuidsWithSdp() { return false; }
    public boolean createBond() { return false; }

    // GATT. a4l does not connect to LE devices yet: the BluetoothGatt returned reports the
    // attempt to the callback as failed (see BluetoothGatt).
    public BluetoothGatt connectGatt(android.content.Context context, boolean autoConnect,
            BluetoothGattCallback callback) {
        return connectGatt(context, autoConnect, callback, TRANSPORT_AUTO);
    }
    public BluetoothGatt connectGatt(android.content.Context context, boolean autoConnect,
            BluetoothGattCallback callback, int transport) {
        return connectGatt(context, autoConnect, callback, transport, PHY_LE_1M_MASK);
    }
    public BluetoothGatt connectGatt(android.content.Context context, boolean autoConnect,
            BluetoothGattCallback callback, int transport, int phy) {
        return connectGatt(context, autoConnect, callback, transport, phy, null);
    }
    public BluetoothGatt connectGatt(android.content.Context context, boolean autoConnect,
            BluetoothGattCallback callback, int transport, int phy,
            android.os.Handler handler) {
        if (callback == null) throw new NullPointerException("callback is null");
        final BluetoothGatt gatt = new BluetoothGatt(this, callback, handler);
        gatt.reportUnreachable();
        return gatt;
    }
    @Override public String toString() { return mAddress; }
    @Override public boolean equals(Object o) {
        return (o instanceof BluetoothDevice) && mAddress.equals(((BluetoothDevice) o).mAddress);
    }
    @Override public int hashCode() { return mAddress.hashCode(); }

    // Parcelable so it can ride as EXTRA_DEVICE in ACTION_FOUND / ACTION_BOND_STATE_CHANGED.
    @Override public int describeContents() { return 0; }
    @Override public void writeToParcel(android.os.Parcel out, int flags) { out.writeString(mAddress); }
    public static final android.os.Parcelable.Creator<BluetoothDevice> CREATOR =
            new android.os.Parcelable.Creator<BluetoothDevice>() {
                @Override public BluetoothDevice createFromParcel(android.os.Parcel in) {
                    return new BluetoothDevice(in.readString());
                }
                @Override public BluetoothDevice[] newArray(int size) {
                    return new BluetoothDevice[size];
                }
            };
}
