// SPDX-License-Identifier: Apache-2.0
// Provenance: android.bluetooth.le public API as the Bluetooth module lists it (AOSP
// packages/modules/Bluetooth/framework/api/current.txt, Apache-2.0) and as the Android SDK
// documents it. Clean-room boot-classpath shim: the real class lives in an apex module that
// a4l does not load. No GPL-3.0 sources. See docs/bluetooth-scope.md.
package android.bluetooth.le;

import android.os.ParcelUuid;
import java.util.List;
import java.util.Map;
import java.util.UUID;

/**
 * What a scan result must have to be reported: an address, a name, a service UUID, service
 * data or manufacturer data, the last three under a mask. Filtering by advertising data type
 * and by solicitation UUID is kept and read back, and not matched.
 */
public final class ScanFilter implements android.os.Parcelable {
    private final String mDeviceName, mDeviceAddress;
    private final ParcelUuid mServiceUuid, mServiceUuidMask;
    private final ParcelUuid mServiceSolicitationUuid, mServiceSolicitationUuidMask;
    private final ParcelUuid mServiceDataUuid;
    private final byte[] mServiceData, mServiceDataMask;
    private final int mManufacturerId;
    private final byte[] mManufacturerData, mManufacturerDataMask;
    private final int mAdvertisingDataType;
    private final byte[] mAdvertisingData, mAdvertisingDataMask;

    private ScanFilter(Builder b) {
        mDeviceName = b.mDeviceName;
        mDeviceAddress = b.mDeviceAddress;
        mServiceUuid = b.mServiceUuid;
        mServiceUuidMask = b.mServiceUuidMask;
        mServiceSolicitationUuid = b.mServiceSolicitationUuid;
        mServiceSolicitationUuidMask = b.mServiceSolicitationUuidMask;
        mServiceDataUuid = b.mServiceDataUuid;
        mServiceData = b.mServiceData;
        mServiceDataMask = b.mServiceDataMask;
        mManufacturerId = b.mManufacturerId;
        mManufacturerData = b.mManufacturerData;
        mManufacturerDataMask = b.mManufacturerDataMask;
        mAdvertisingDataType = b.mAdvertisingDataType;
        mAdvertisingData = b.mAdvertisingData;
        mAdvertisingDataMask = b.mAdvertisingDataMask;
    }

    public String getDeviceName() { return mDeviceName; }
    public String getDeviceAddress() { return mDeviceAddress; }
    public ParcelUuid getServiceUuid() { return mServiceUuid; }
    public ParcelUuid getServiceUuidMask() { return mServiceUuidMask; }
    public ParcelUuid getServiceSolicitationUuid() { return mServiceSolicitationUuid; }
    public ParcelUuid getServiceSolicitationUuidMask() { return mServiceSolicitationUuidMask; }
    public ParcelUuid getServiceDataUuid() { return mServiceDataUuid; }
    public byte[] getServiceData() { return mServiceData; }
    public byte[] getServiceDataMask() { return mServiceDataMask; }
    public int getManufacturerId() { return mManufacturerId; }
    public byte[] getManufacturerData() { return mManufacturerData; }
    public byte[] getManufacturerDataMask() { return mManufacturerDataMask; }
    public int getAdvertisingDataType() { return mAdvertisingDataType; }
    public byte[] getAdvertisingData() { return mAdvertisingData; }
    public byte[] getAdvertisingDataMask() { return mAdvertisingDataMask; }

    private static boolean uuidMatches(UUID want, UUID mask, UUID got) {
        if (mask == null) return want.equals(got);
        return (want.getLeastSignificantBits() & mask.getLeastSignificantBits())
                        == (got.getLeastSignificantBits() & mask.getLeastSignificantBits())
                && (want.getMostSignificantBits() & mask.getMostSignificantBits())
                        == (got.getMostSignificantBits() & mask.getMostSignificantBits());
    }

    // Whether got begins with want, under the mask where there is one.
    private static boolean dataMatches(byte[] want, byte[] mask, byte[] got) {
        if (got == null || got.length < want.length) return false;
        for (int i = 0; i < want.length; i++) {
            final int m = mask != null ? mask[i] : 0xFF;
            if ((want[i] & m) != (got[i] & m)) return false;
        }
        return true;
    }

    public boolean matches(ScanResult scanResult) {
        if (scanResult == null) return false;
        final android.bluetooth.BluetoothDevice device = scanResult.getDevice();
        if (mDeviceAddress != null
                && (device == null || !mDeviceAddress.equals(device.getAddress()))) {
            return false;
        }
        final ScanRecord record = scanResult.getScanRecord();
        final boolean needsRecord = mDeviceName != null || mServiceUuid != null
                || mServiceDataUuid != null || mManufacturerId >= 0;
        if (record == null) return !needsRecord;
        if (mDeviceName != null && !mDeviceName.equals(record.getDeviceName())) return false;
        if (mServiceUuid != null) {
            final List<ParcelUuid> uuids = record.getServiceUuids();
            boolean found = false;
            if (uuids != null) {
                final UUID mask = mServiceUuidMask != null ? mServiceUuidMask.getUuid() : null;
                for (ParcelUuid u : uuids) {
                    if (uuidMatches(mServiceUuid.getUuid(), mask, u.getUuid())) {
                        found = true;
                        break;
                    }
                }
            }
            if (!found) return false;
        }
        if (mServiceDataUuid != null) {
            final Map<ParcelUuid, byte[]> all = record.getServiceData();
            if (!all.containsKey(mServiceDataUuid)) return false;
            if (mServiceData != null && !dataMatches(mServiceData, mServiceDataMask,
                    all.get(mServiceDataUuid))) {
                return false;
            }
        }
        if (mManufacturerId >= 0) {
            final byte[] got = record.getManufacturerSpecificData(mManufacturerId);
            if (got == null) return false;
            if (mManufacturerData != null
                    && !dataMatches(mManufacturerData, mManufacturerDataMask, got)) {
                return false;
            }
        }
        return true;
    }

    @Override public int describeContents() { return 0; }
    @Override public void writeToParcel(android.os.Parcel out, int flags) {
        out.writeString(mDeviceName);
        out.writeString(mDeviceAddress);
        out.writeTypedObject(mServiceUuid, flags);
        out.writeTypedObject(mServiceUuidMask, flags);
        out.writeTypedObject(mServiceSolicitationUuid, flags);
        out.writeTypedObject(mServiceSolicitationUuidMask, flags);
        out.writeTypedObject(mServiceDataUuid, flags);
        out.writeByteArray(mServiceData);
        out.writeByteArray(mServiceDataMask);
        out.writeInt(mManufacturerId);
        out.writeByteArray(mManufacturerData);
        out.writeByteArray(mManufacturerDataMask);
        out.writeInt(mAdvertisingDataType);
        out.writeByteArray(mAdvertisingData);
        out.writeByteArray(mAdvertisingDataMask);
    }
    public static final android.os.Parcelable.Creator<ScanFilter> CREATOR =
            new android.os.Parcelable.Creator<ScanFilter>() {
                @Override public ScanFilter createFromParcel(android.os.Parcel in) {
                    final Builder b = new Builder();
                    b.mDeviceName = in.readString();
                    b.mDeviceAddress = in.readString();
                    b.mServiceUuid = in.readTypedObject(ParcelUuid.CREATOR);
                    b.mServiceUuidMask = in.readTypedObject(ParcelUuid.CREATOR);
                    b.mServiceSolicitationUuid = in.readTypedObject(ParcelUuid.CREATOR);
                    b.mServiceSolicitationUuidMask = in.readTypedObject(ParcelUuid.CREATOR);
                    b.mServiceDataUuid = in.readTypedObject(ParcelUuid.CREATOR);
                    b.mServiceData = in.createByteArray();
                    b.mServiceDataMask = in.createByteArray();
                    b.mManufacturerId = in.readInt();
                    b.mManufacturerData = in.createByteArray();
                    b.mManufacturerDataMask = in.createByteArray();
                    b.mAdvertisingDataType = in.readInt();
                    b.mAdvertisingData = in.createByteArray();
                    b.mAdvertisingDataMask = in.createByteArray();
                    return b.build();
                }
                @Override public ScanFilter[] newArray(int size) { return new ScanFilter[size]; }
            };

    public static final class Builder {
        private String mDeviceName, mDeviceAddress;
        private ParcelUuid mServiceUuid, mServiceUuidMask;
        private ParcelUuid mServiceSolicitationUuid, mServiceSolicitationUuidMask;
        private ParcelUuid mServiceDataUuid;
        private byte[] mServiceData, mServiceDataMask;
        private int mManufacturerId = -1;
        private byte[] mManufacturerData, mManufacturerDataMask;
        private int mAdvertisingDataType = ScanRecord.DATA_TYPE_NONE;
        private byte[] mAdvertisingData, mAdvertisingDataMask;
        public Builder() {}

        private static void checkMask(byte[] data, byte[] mask, String what) {
            if (mask == null) return;
            if (data == null) throw new IllegalArgumentException(what + " is null while mask is not null");
            if (data.length != mask.length) {
                throw new IllegalArgumentException("size mismatch for " + what + " and mask");
            }
        }
        public Builder setDeviceName(String deviceName) {
            mDeviceName = deviceName;
            return this;
        }
        public Builder setDeviceAddress(String deviceAddress) {
            if (deviceAddress != null
                    && !android.bluetooth.BluetoothAdapter.checkBluetoothAddress(deviceAddress)) {
                throw new IllegalArgumentException("invalid device address " + deviceAddress);
            }
            mDeviceAddress = deviceAddress;
            return this;
        }
        public Builder setServiceUuid(ParcelUuid serviceUuid) {
            mServiceUuid = serviceUuid;
            mServiceUuidMask = null;
            return this;
        }
        public Builder setServiceUuid(ParcelUuid serviceUuid, ParcelUuid uuidMask) {
            if (uuidMask != null && serviceUuid == null) {
                throw new IllegalArgumentException("uuid is null while uuidMask is not null!");
            }
            mServiceUuid = serviceUuid;
            mServiceUuidMask = uuidMask;
            return this;
        }
        public Builder setServiceSolicitationUuid(ParcelUuid serviceSolicitationUuid) {
            mServiceSolicitationUuid = serviceSolicitationUuid;
            mServiceSolicitationUuidMask = null;
            return this;
        }
        public Builder setServiceSolicitationUuid(ParcelUuid serviceSolicitationUuid,
                ParcelUuid solicitationUuidMask) {
            if (solicitationUuidMask != null && serviceSolicitationUuid == null) {
                throw new IllegalArgumentException(
                        "SolicitationUuid is null while SolicitationUuidMask is not null!");
            }
            mServiceSolicitationUuid = serviceSolicitationUuid;
            mServiceSolicitationUuidMask = solicitationUuidMask;
            return this;
        }
        public Builder setServiceData(ParcelUuid serviceDataUuid, byte[] serviceData) {
            return setServiceData(serviceDataUuid, serviceData, null);
        }
        public Builder setServiceData(ParcelUuid serviceDataUuid, byte[] serviceData,
                byte[] serviceDataMask) {
            if (serviceDataUuid == null) {
                throw new IllegalArgumentException("serviceDataUuid is null");
            }
            checkMask(serviceData, serviceDataMask, "service data");
            mServiceDataUuid = serviceDataUuid;
            mServiceData = serviceData;
            mServiceDataMask = serviceDataMask;
            return this;
        }
        public Builder setManufacturerData(int manufacturerId, byte[] manufacturerData) {
            return setManufacturerData(manufacturerId, manufacturerData, null);
        }
        public Builder setManufacturerData(int manufacturerId, byte[] manufacturerData,
                byte[] manufacturerDataMask) {
            if (manufacturerData != null && manufacturerId < 0) {
                throw new IllegalArgumentException("invalid manufacture id");
            }
            checkMask(manufacturerData, manufacturerDataMask, "manufacturerData");
            mManufacturerId = manufacturerId;
            mManufacturerData = manufacturerData;
            mManufacturerDataMask = manufacturerDataMask;
            return this;
        }
        public Builder setAdvertisingDataType(int advertisingDataType) {
            mAdvertisingDataType = advertisingDataType;
            return this;
        }
        public Builder setAdvertisingDataTypeWithData(int advertisingDataType,
                byte[] advertisingData, byte[] advertisingDataMask) {
            if (advertisingData == null || advertisingDataMask == null
                    || advertisingData.length != advertisingDataMask.length) {
                throw new IllegalArgumentException("advertising data and mask must match");
            }
            mAdvertisingDataType = advertisingDataType;
            mAdvertisingData = advertisingData;
            mAdvertisingDataMask = advertisingDataMask;
            return this;
        }
        public ScanFilter build() { return new ScanFilter(this); }
    }
}
