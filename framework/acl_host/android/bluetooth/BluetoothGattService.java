// SPDX-License-Identifier: Apache-2.0
// Provenance: android.bluetooth public API as the Bluetooth module lists it (AOSP
// packages/modules/Bluetooth/framework/api/current.txt, Apache-2.0) and as the Android SDK
// documents it. Clean-room boot-classpath shim: the real class lives in an apex module that
// a4l does not load. No GPL-3.0 sources. See docs/bluetooth-scope.md.
package android.bluetooth;

import java.util.ArrayList;
import java.util.List;
import java.util.UUID;

/** A GATT service: a UUID, a type, its characteristics and the services it includes. */
public class BluetoothGattService implements android.os.Parcelable {
    public static final int SERVICE_TYPE_PRIMARY = 0;
    public static final int SERVICE_TYPE_SECONDARY = 1;

    protected List<BluetoothGattCharacteristic> mCharacteristics = new ArrayList<>();
    protected List<BluetoothGattService> mIncludedServices = new ArrayList<>();
    private final UUID mUuid;
    private final int mInstance;
    private final int mType;

    public BluetoothGattService(UUID uuid, int serviceType) { this(uuid, 0, serviceType); }
    BluetoothGattService(UUID uuid, int instance, int serviceType) {
        mUuid = uuid;
        mInstance = instance;
        mType = serviceType;
    }

    public boolean addService(BluetoothGattService service) {
        mIncludedServices.add(service);
        return true;
    }
    public boolean addCharacteristic(BluetoothGattCharacteristic characteristic) {
        mCharacteristics.add(characteristic);
        characteristic.setService(this);
        return true;
    }
    public UUID getUuid() { return mUuid; }
    public int getInstanceId() { return mInstance; }
    public int getType() { return mType; }
    public List<BluetoothGattService> getIncludedServices() { return mIncludedServices; }
    public List<BluetoothGattCharacteristic> getCharacteristics() { return mCharacteristics; }
    public BluetoothGattCharacteristic getCharacteristic(UUID uuid) {
        for (BluetoothGattCharacteristic c : mCharacteristics) {
            if (c.getUuid().equals(uuid)) return c;
        }
        return null;
    }

    // Included services are not written: they are the server's other services, which the
    // reader has in their own right.
    @Override public int describeContents() { return 0; }
    @Override public void writeToParcel(android.os.Parcel out, int flags) {
        out.writeParcelable(new android.os.ParcelUuid(mUuid), 0);
        out.writeInt(mInstance);
        out.writeInt(mType);
        out.writeTypedList(mCharacteristics);
    }
    public static final android.os.Parcelable.Creator<BluetoothGattService> CREATOR =
            new android.os.Parcelable.Creator<BluetoothGattService>() {
                @Override public BluetoothGattService createFromParcel(android.os.Parcel in) {
                    android.os.ParcelUuid u =
                            in.readParcelable(android.os.ParcelUuid.class.getClassLoader());
                    int instance = in.readInt();
                    BluetoothGattService s =
                            new BluetoothGattService(u.getUuid(), instance, in.readInt());
                    List<BluetoothGattCharacteristic> cs =
                            in.createTypedArrayList(BluetoothGattCharacteristic.CREATOR);
                    if (cs != null) for (BluetoothGattCharacteristic c : cs) s.addCharacteristic(c);
                    return s;
                }
                @Override public BluetoothGattService[] newArray(int size) {
                    return new BluetoothGattService[size];
                }
            };
}
