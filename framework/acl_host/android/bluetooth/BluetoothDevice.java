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
    public static final String ACTION_UUID = "android.bluetooth.device.action.UUID";
    public static final String EXTRA_UUID = "android.bluetooth.device.extra.UUID";
    public static final String ACTION_BOND_STATE_CHANGED = "android.bluetooth.device.action.BOND_STATE_CHANGED";
    public static final String ACTION_ACL_CONNECTED = "android.bluetooth.device.action.ACL_CONNECTED";
    public static final String ACTION_ACL_DISCONNECTED = "android.bluetooth.device.action.ACL_DISCONNECTED";
    public static final String EXTRA_DEVICE = "android.bluetooth.device.extra.DEVICE";
    public static final String EXTRA_NAME = "android.bluetooth.device.extra.NAME";
    public static final String EXTRA_BOND_STATE = "android.bluetooth.device.extra.BOND_STATE";
    public static final String EXTRA_PREVIOUS_BOND_STATE =
            "android.bluetooth.device.extra.PREVIOUS_BOND_STATE";

    private final String mAddress;

    BluetoothDevice(String address) { mAddress = address != null ? address : ""; }

    public String getAddress() { return mAddress; }
    public String getName() {
        org.acl.internal.BluetoothBridge.need("android.permission.BLUETOOTH_CONNECT");
        String n = org.acl.internal.BluetoothBridge.deviceName(mAddress);
        return (n == null || n.isEmpty()) ? null : n;
    }
    public String getAlias() { return getName(); }
    public int getBondState() {
        org.acl.internal.BluetoothBridge.need("android.permission.BLUETOOTH_CONNECT");
        if (org.acl.internal.BluetoothBridge.isBonding(mAddress)) return BOND_BONDING;
        return org.acl.internal.BluetoothBridge.deviceBondState(mAddress);
    }
    public int getType() {
        org.acl.internal.BluetoothBridge.need("android.permission.BLUETOOTH_CONNECT");
        return org.acl.internal.BluetoothBridge.deviceType(mAddress);
    }
    public BluetoothClass getBluetoothClass() {
        org.acl.internal.BluetoothBridge.need("android.permission.BLUETOOTH_CONNECT");
        return new BluetoothClass(org.acl.internal.BluetoothBridge.deviceClass(mAddress));
    }

    // The service UUIDs the host's Bluetooth daemon holds for the device: those it found by
    // SDP or GATT discovery on a link, and those the device advertised. Null where it holds
    // none, as on Android.
    public android.os.ParcelUuid[] getUuids() {
        org.acl.internal.BluetoothBridge.need("android.permission.BLUETOOTH_CONNECT");
        final String[] found = org.acl.internal.BluetoothBridge.deviceUuids(mAddress);
        if (found == null) return null;
        final java.util.List<android.os.ParcelUuid> uuids = new java.util.ArrayList<>();
        for (String u : found) {
            try {
                uuids.add(android.os.ParcelUuid.fromString(u));
            } catch (IllegalArgumentException e) {
                // Not a UUID: left out.
            }
        }
        return uuids.toArray(new android.os.ParcelUuid[0]);
    }
    // Android runs a service discovery and broadcasts ACTION_UUID with what it found, or with
    // the UUIDs it holds where discovery fails. The daemon discovers services itself when a
    // link comes up and has no call to ask for it otherwise, so the UUIDs it holds now are
    // broadcast.
    public boolean fetchUuidsWithSdp() {
        org.acl.internal.BluetoothBridge.uuidsFound(this, getUuids());  // getUuids checks
        return true;
    }
    // Pair with the device, through the host's Bluetooth daemon. What the user has to confirm
    // or type is asked by a4l, in a dialog of its own, as Android asks in the system's. The
    // outcome arrives as ACTION_BOND_STATE_CHANGED.
    public boolean createBond() {
        org.acl.internal.BluetoothBridge.need("android.permission.BLUETOOTH_CONNECT");
        if (getBondState() != BOND_NONE) return false;
        return org.acl.internal.BluetoothBridge.pair(mAddress);
    }

    // GATT, over the host's Bluetooth daemon (see BluetoothGatt). autoConnect, the transport
    // and the PHY are the daemon's to choose.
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
        org.acl.internal.BluetoothBridge.need("android.permission.BLUETOOTH_CONNECT");
        if (callback == null) throw new NullPointerException("callback is null");
        final BluetoothGatt gatt = new BluetoothGatt(this, callback, handler);
        gatt.connect();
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

    /** BluetoothStatusCodes.ERROR_DEVICE_NOT_BONDED: the name the user gave it stays. */
    public int setAlias(String alias) { return 3; }
    // The user confirms and types in a4l's own dialog (createBond).
    public boolean setPin(byte[] pin) { return false; }
    public boolean setPairingConfirmation(boolean confirm) { return false; }
    // Made here, and refused when connected.
    public BluetoothSocket createRfcommSocketToServiceRecord(java.util.UUID uuid)
            throws java.io.IOException {
        return new BluetoothSocket(this, BluetoothSocket.TYPE_RFCOMM);
    }
    public BluetoothSocket createInsecureRfcommSocketToServiceRecord(java.util.UUID uuid)
            throws java.io.IOException {
        return createRfcommSocketToServiceRecord(uuid);
    }
    public BluetoothSocket createL2capChannel(int psm) throws java.io.IOException {
        return new BluetoothSocket(this, BluetoothSocket.TYPE_L2CAP);
    }
    public BluetoothSocket createInsecureL2capChannel(int psm) throws java.io.IOException {
        return createL2capChannel(psm);
    }
}
