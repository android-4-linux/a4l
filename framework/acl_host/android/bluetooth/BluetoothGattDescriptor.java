// SPDX-License-Identifier: Apache-2.0
// Provenance: android.bluetooth public API as the Bluetooth module lists it (AOSP
// packages/modules/Bluetooth/framework/api/current.txt, Apache-2.0) and as the Android SDK
// documents it. Clean-room boot-classpath shim: the real class lives in an apex module that
// a4l does not load. No GPL-3.0 sources. See docs/bluetooth-scope.md.
package android.bluetooth;

import java.util.UUID;

/** A GATT descriptor: a UUID, permissions and a value, under a characteristic. */
public class BluetoothGattDescriptor implements android.os.Parcelable {
    public static final byte[] ENABLE_NOTIFICATION_VALUE = {0x01, 0x00};
    public static final byte[] ENABLE_INDICATION_VALUE = {0x02, 0x00};
    public static final byte[] DISABLE_NOTIFICATION_VALUE = {0x00, 0x00};
    public static final int PERMISSION_READ = 0x01;
    public static final int PERMISSION_READ_ENCRYPTED = 0x02;
    public static final int PERMISSION_READ_ENCRYPTED_MITM = 0x04;
    public static final int PERMISSION_WRITE = 0x10;
    public static final int PERMISSION_WRITE_ENCRYPTED = 0x20;
    public static final int PERMISSION_WRITE_ENCRYPTED_MITM = 0x40;
    public static final int PERMISSION_WRITE_SIGNED = 0x80;
    public static final int PERMISSION_WRITE_SIGNED_MITM = 0x100;

    private final UUID mUuid;
    private final int mInstance;
    private final int mPermissions;
    private BluetoothGattCharacteristic mCharacteristic;
    private byte[] mValue;

    public BluetoothGattDescriptor(UUID uuid, int permissions) { this(uuid, 0, permissions); }
    BluetoothGattDescriptor(UUID uuid, int instance, int permissions) {
        mUuid = uuid;
        mInstance = instance;
        mPermissions = permissions;
    }

    public BluetoothGattCharacteristic getCharacteristic() { return mCharacteristic; }
    void setCharacteristic(BluetoothGattCharacteristic c) { mCharacteristic = c; }
    public UUID getUuid() { return mUuid; }
    int getInstanceId() { return mInstance; }
    public int getPermissions() { return mPermissions; }
    @Deprecated public byte[] getValue() { return mValue; }
    @Deprecated public boolean setValue(byte[] value) { mValue = value; return true; }

    @Override public int describeContents() { return 0; }
    @Override public void writeToParcel(android.os.Parcel out, int flags) {
        out.writeParcelable(new android.os.ParcelUuid(mUuid), 0);
        out.writeInt(mInstance);
        out.writeInt(mPermissions);
    }
    public static final android.os.Parcelable.Creator<BluetoothGattDescriptor> CREATOR =
            new android.os.Parcelable.Creator<BluetoothGattDescriptor>() {
                @Override public BluetoothGattDescriptor createFromParcel(android.os.Parcel in) {
                    android.os.ParcelUuid u =
                            in.readParcelable(android.os.ParcelUuid.class.getClassLoader());
                    int instance = in.readInt();
                    return new BluetoothGattDescriptor(u.getUuid(), instance, in.readInt());
                }
                @Override public BluetoothGattDescriptor[] newArray(int size) {
                    return new BluetoothGattDescriptor[size];
                }
            };
}
