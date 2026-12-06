// SPDX-License-Identifier: Apache-2.0
// Provenance: android.bluetooth public API as the Bluetooth module lists it (AOSP
// packages/modules/Bluetooth/framework/api/current.txt, Apache-2.0) and as the Android SDK
// documents it. Clean-room boot-classpath shim: the real class lives in an apex module that
// a4l does not load. No GPL-3.0 sources. See docs/bluetooth-scope.md.
package android.bluetooth;

import java.util.ArrayList;
import java.util.List;
import java.util.UUID;

/** A GATT characteristic: a UUID, properties, permissions, a value and its descriptors. */
public class BluetoothGattCharacteristic implements android.os.Parcelable {
    public static final int PROPERTY_BROADCAST = 0x01;
    public static final int PROPERTY_READ = 0x02;
    public static final int PROPERTY_WRITE_NO_RESPONSE = 0x04;
    public static final int PROPERTY_WRITE = 0x08;
    public static final int PROPERTY_NOTIFY = 0x10;
    public static final int PROPERTY_INDICATE = 0x20;
    public static final int PROPERTY_SIGNED_WRITE = 0x40;
    public static final int PROPERTY_EXTENDED_PROPS = 0x80;
    public static final int PERMISSION_READ = 0x01;
    public static final int PERMISSION_READ_ENCRYPTED = 0x02;
    public static final int PERMISSION_READ_ENCRYPTED_MITM = 0x04;
    public static final int PERMISSION_WRITE = 0x10;
    public static final int PERMISSION_WRITE_ENCRYPTED = 0x20;
    public static final int PERMISSION_WRITE_ENCRYPTED_MITM = 0x40;
    public static final int PERMISSION_WRITE_SIGNED = 0x80;
    public static final int PERMISSION_WRITE_SIGNED_MITM = 0x100;
    public static final int WRITE_TYPE_NO_RESPONSE = 0x01;
    public static final int WRITE_TYPE_DEFAULT = 0x02;
    public static final int WRITE_TYPE_SIGNED = 0x04;
    // A format's low four bits are its length in bytes.
    public static final int FORMAT_UINT8 = 0x11;
    public static final int FORMAT_UINT16 = 0x12;
    public static final int FORMAT_UINT32 = 0x14;
    public static final int FORMAT_SINT8 = 0x21;
    public static final int FORMAT_SINT16 = 0x22;
    public static final int FORMAT_SINT32 = 0x24;
    public static final int FORMAT_SFLOAT = 0x32;
    public static final int FORMAT_FLOAT = 0x34;

    protected List<BluetoothGattDescriptor> mDescriptors = new ArrayList<>();
    private final UUID mUuid;
    private final int mInstance;
    private final int mProperties;
    private final int mPermissions;
    private int mWriteType;
    private BluetoothGattService mService;
    private byte[] mValue;

    public BluetoothGattCharacteristic(UUID uuid, int properties, int permissions) {
        this(uuid, 0, properties, permissions);
    }
    BluetoothGattCharacteristic(UUID uuid, int instance, int properties, int permissions) {
        mUuid = uuid;
        mInstance = instance;
        mProperties = properties;
        mPermissions = permissions;
        mWriteType = (properties & PROPERTY_WRITE_NO_RESPONSE) != 0
                ? WRITE_TYPE_NO_RESPONSE : WRITE_TYPE_DEFAULT;
    }

    public boolean addDescriptor(BluetoothGattDescriptor descriptor) {
        mDescriptors.add(descriptor);
        descriptor.setCharacteristic(this);
        return true;
    }
    public BluetoothGattService getService() { return mService; }
    void setService(BluetoothGattService service) { mService = service; }
    public UUID getUuid() { return mUuid; }
    public int getInstanceId() { return mInstance; }
    public int getProperties() { return mProperties; }
    public int getPermissions() { return mPermissions; }
    public int getWriteType() { return mWriteType; }
    public void setWriteType(int writeType) { mWriteType = writeType; }
    public List<BluetoothGattDescriptor> getDescriptors() { return mDescriptors; }
    public BluetoothGattDescriptor getDescriptor(UUID uuid) {
        for (BluetoothGattDescriptor d : mDescriptors) {
            if (d.getUuid().equals(uuid)) return d;
        }
        return null;
    }

    @Deprecated public byte[] getValue() { return mValue; }
    @Deprecated public boolean setValue(byte[] value) { mValue = value; return true; }

    private static int lengthOf(int formatType) { return formatType & 0xF; }

    // The bytes at offset as a little-endian unsigned number, or -1 where they do not fit.
    private long unsignedAt(int offset, int length) {
        if (mValue == null || offset < 0 || length < 1 || offset + length > mValue.length) {
            return -1;
        }
        long v = 0;
        for (int i = 0; i < length; i++) v |= (mValue[offset + i] & 0xFFL) << (8 * i);
        return v;
    }
    private static int signed(long v, int bits) {
        final long sign = 1L << (bits - 1);
        return (int) ((v ^ sign) - sign);
    }

    @Deprecated public Integer getIntValue(int formatType, int offset) {
        final int n = lengthOf(formatType);
        final long v = unsignedAt(offset, n);
        if (v < 0) return null;
        switch (formatType) {
            case FORMAT_UINT8: case FORMAT_UINT16: case FORMAT_UINT32: return (int) v;
            case FORMAT_SINT8: case FORMAT_SINT16: case FORMAT_SINT32: return signed(v, 8 * n);
            default: return null;
        }
    }

    // IEEE 11073 floats: a signed mantissa and a signed power of ten.
    @Deprecated public Float getFloatValue(int formatType, int offset) {
        final long v = unsignedAt(offset, lengthOf(formatType));
        if (v < 0) return null;
        if (formatType == FORMAT_SFLOAT) {
            return (float) (signed(v & 0xFFF, 12) * Math.pow(10, signed(v >> 12, 4)));
        }
        if (formatType == FORMAT_FLOAT) {
            return (float) (signed(v & 0xFFFFFF, 24) * Math.pow(10, signed(v >> 24, 8)));
        }
        return null;
    }

    @Deprecated public String getStringValue(int offset) {
        if (mValue == null || offset < 0 || offset > mValue.length) return null;
        return new String(mValue, offset, mValue.length - offset);
    }

    private void put(long v, int length, int offset) {
        if (mValue == null || mValue.length < offset + length) {
            final byte[] grown = new byte[offset + length];
            if (mValue != null) System.arraycopy(mValue, 0, grown, 0, mValue.length);
            mValue = grown;
        }
        for (int i = 0; i < length; i++) mValue[offset + i] = (byte) (v >> (8 * i));
    }

    @Deprecated public boolean setValue(int value, int formatType, int offset) {
        switch (formatType) {
            case FORMAT_UINT8: case FORMAT_UINT16: case FORMAT_UINT32:
            case FORMAT_SINT8: case FORMAT_SINT16: case FORMAT_SINT32:
                if (offset < 0) return false;
                put(value, lengthOf(formatType), offset);
                return true;
            default:
                return false;
        }
    }

    @Deprecated public boolean setValue(int mantissa, int exponent, int formatType, int offset) {
        if (offset < 0) return false;
        if (formatType == FORMAT_SFLOAT) {
            put((mantissa & 0xFFF) | ((exponent & 0xF) << 12), 2, offset);
            return true;
        }
        if (formatType == FORMAT_FLOAT) {
            put((mantissa & 0xFFFFFFL) | ((exponent & 0xFFL) << 24), 4, offset);
            return true;
        }
        return false;
    }

    @Deprecated public boolean setValue(String value) {
        mValue = value.getBytes();
        return true;
    }

    @Override public int describeContents() { return 0; }
    @Override public void writeToParcel(android.os.Parcel out, int flags) {
        out.writeParcelable(new android.os.ParcelUuid(mUuid), 0);
        out.writeInt(mInstance);
        out.writeInt(mProperties);
        out.writeInt(mPermissions);
        out.writeInt(mWriteType);
        out.writeTypedList(mDescriptors);
    }
    public static final android.os.Parcelable.Creator<BluetoothGattCharacteristic> CREATOR =
            new android.os.Parcelable.Creator<BluetoothGattCharacteristic>() {
                @Override public BluetoothGattCharacteristic createFromParcel(
                        android.os.Parcel in) {
                    android.os.ParcelUuid u =
                            in.readParcelable(android.os.ParcelUuid.class.getClassLoader());
                    int instance = in.readInt();
                    int properties = in.readInt();
                    BluetoothGattCharacteristic c = new BluetoothGattCharacteristic(
                            u.getUuid(), instance, properties, in.readInt());
                    c.mWriteType = in.readInt();
                    List<BluetoothGattDescriptor> ds =
                            in.createTypedArrayList(BluetoothGattDescriptor.CREATOR);
                    if (ds != null) for (BluetoothGattDescriptor d : ds) c.addDescriptor(d);
                    return c;
                }
                @Override public BluetoothGattCharacteristic[] newArray(int size) {
                    return new BluetoothGattCharacteristic[size];
                }
            };
}
