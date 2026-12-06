// SPDX-License-Identifier: Apache-2.0
// Provenance: android.bluetooth.le public API as the Bluetooth module lists it (AOSP
// packages/modules/Bluetooth/framework/api/current.txt, Apache-2.0) and as the Android SDK
// documents it. Clean-room boot-classpath shim: the real class lives in an apex module that
// a4l does not load. No GPL-3.0 sources. See docs/bluetooth-scope.md.
package android.bluetooth.le;

import android.os.ParcelUuid;
import android.util.SparseArray;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/**
 * What to advertise: service UUIDs, service data, manufacturer data, and whether to add the
 * device name and transmit power. Transport discovery data is not carried.
 */
public final class AdvertiseData implements android.os.Parcelable {
    private final List<ParcelUuid> mServiceUuids, mServiceSolicitationUuids;
    private final SparseArray<byte[]> mManufacturerSpecificData;
    private final Map<ParcelUuid, byte[]> mServiceData;
    private final boolean mIncludeTxPowerLevel, mIncludeDeviceName;

    private AdvertiseData(List<ParcelUuid> serviceUuids, List<ParcelUuid> solicitationUuids,
            SparseArray<byte[]> manufacturerData, Map<ParcelUuid, byte[]> serviceData,
            boolean includeTxPowerLevel, boolean includeDeviceName) {
        mServiceUuids = serviceUuids;
        mServiceSolicitationUuids = solicitationUuids;
        mManufacturerSpecificData = manufacturerData;
        mServiceData = serviceData;
        mIncludeTxPowerLevel = includeTxPowerLevel;
        mIncludeDeviceName = includeDeviceName;
    }
    public List<ParcelUuid> getServiceUuids() { return mServiceUuids; }
    public List<ParcelUuid> getServiceSolicitationUuids() { return mServiceSolicitationUuids; }
    public SparseArray<byte[]> getManufacturerSpecificData() { return mManufacturerSpecificData; }
    public Map<ParcelUuid, byte[]> getServiceData() { return mServiceData; }
    public boolean getIncludeTxPowerLevel() { return mIncludeTxPowerLevel; }
    public boolean getIncludeDeviceName() { return mIncludeDeviceName; }

    @Override public int describeContents() { return 0; }
    @Override public void writeToParcel(android.os.Parcel out, int flags) {
        out.writeTypedList(mServiceUuids);
        out.writeTypedList(mServiceSolicitationUuids);
        out.writeInt(mManufacturerSpecificData.size());
        for (int i = 0; i < mManufacturerSpecificData.size(); i++) {
            out.writeInt(mManufacturerSpecificData.keyAt(i));
            out.writeByteArray(mManufacturerSpecificData.valueAt(i));
        }
        out.writeInt(mServiceData.size());
        for (Map.Entry<ParcelUuid, byte[]> e : mServiceData.entrySet()) {
            out.writeTypedObject(e.getKey(), flags);
            out.writeByteArray(e.getValue());
        }
        out.writeInt(mIncludeTxPowerLevel ? 1 : 0);
        out.writeInt(mIncludeDeviceName ? 1 : 0);
    }
    public static final android.os.Parcelable.Creator<AdvertiseData> CREATOR =
            new android.os.Parcelable.Creator<AdvertiseData>() {
                @Override public AdvertiseData createFromParcel(android.os.Parcel in) {
                    Builder b = new Builder();
                    List<ParcelUuid> uuids = in.createTypedArrayList(ParcelUuid.CREATOR);
                    if (uuids != null) for (ParcelUuid u : uuids) b.addServiceUuid(u);
                    uuids = in.createTypedArrayList(ParcelUuid.CREATOR);
                    if (uuids != null) for (ParcelUuid u : uuids) b.addServiceSolicitationUuid(u);
                    for (int n = in.readInt(); n > 0; n--) {
                        int id = in.readInt();
                        b.addManufacturerData(id, in.createByteArray());
                    }
                    for (int n = in.readInt(); n > 0; n--) {
                        ParcelUuid u = in.readTypedObject(ParcelUuid.CREATOR);
                        b.addServiceData(u, in.createByteArray());
                    }
                    b.setIncludeTxPowerLevel(in.readInt() != 0);
                    b.setIncludeDeviceName(in.readInt() != 0);
                    return b.build();
                }
                @Override public AdvertiseData[] newArray(int size) {
                    return new AdvertiseData[size];
                }
            };

    public static final class Builder {
        private final List<ParcelUuid> mServiceUuids = new ArrayList<>();
        private final List<ParcelUuid> mServiceSolicitationUuids = new ArrayList<>();
        private final SparseArray<byte[]> mManufacturerSpecificData = new SparseArray<>();
        private final Map<ParcelUuid, byte[]> mServiceData = new HashMap<>();
        private boolean mIncludeTxPowerLevel, mIncludeDeviceName;
        public Builder() {}
        public Builder addServiceUuid(ParcelUuid serviceUuid) {
            if (serviceUuid == null) throw new IllegalArgumentException("serviceUuid is null");
            mServiceUuids.add(serviceUuid);
            return this;
        }
        public Builder addServiceSolicitationUuid(ParcelUuid serviceSolicitationUuid) {
            if (serviceSolicitationUuid == null) {
                throw new IllegalArgumentException("serviceSolicitationUuid is null");
            }
            mServiceSolicitationUuids.add(serviceSolicitationUuid);
            return this;
        }
        public Builder addServiceData(ParcelUuid serviceDataUuid, byte[] serviceData) {
            if (serviceDataUuid == null || serviceData == null) {
                throw new IllegalArgumentException("serviceDataUuid or serviceData is null");
            }
            mServiceData.put(serviceDataUuid, serviceData);
            return this;
        }
        public Builder addManufacturerData(int manufacturerId, byte[] manufacturerSpecificData) {
            if (manufacturerId < 0) {
                throw new IllegalArgumentException("invalid manufacturerId - " + manufacturerId);
            }
            if (manufacturerSpecificData == null) {
                throw new IllegalArgumentException("manufacturerSpecificData is null");
            }
            mManufacturerSpecificData.put(manufacturerId, manufacturerSpecificData);
            return this;
        }
        public Builder setIncludeTxPowerLevel(boolean includeTxPowerLevel) {
            mIncludeTxPowerLevel = includeTxPowerLevel;
            return this;
        }
        public Builder setIncludeDeviceName(boolean includeDeviceName) {
            mIncludeDeviceName = includeDeviceName;
            return this;
        }
        public AdvertiseData build() {
            return new AdvertiseData(mServiceUuids, mServiceSolicitationUuids,
                    mManufacturerSpecificData, mServiceData, mIncludeTxPowerLevel,
                    mIncludeDeviceName);
        }
    }
}
