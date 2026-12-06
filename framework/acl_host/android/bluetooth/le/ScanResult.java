// SPDX-License-Identifier: Apache-2.0
// Provenance: android.bluetooth.le public API as the Bluetooth module lists it (AOSP
// packages/modules/Bluetooth/framework/api/current.txt, Apache-2.0) and as the Android SDK
// documents it. Clean-room boot-classpath shim: the real class lives in an apex module that
// a4l does not load. No GPL-3.0 sources. See docs/bluetooth-scope.md.
package android.bluetooth.le;

import android.bluetooth.BluetoothDevice;

/** One advertisement a scan saw: the device, its advertising data, and how it was heard. */
public final class ScanResult implements android.os.Parcelable {
    public static final int DATA_COMPLETE = 0x00;
    public static final int DATA_TRUNCATED = 0x02;
    public static final int PHY_UNUSED = 0x00;
    public static final int SID_NOT_PRESENT = 0xFF;
    public static final int TX_POWER_NOT_PRESENT = 0x7F;
    public static final int PERIODIC_INTERVAL_NOT_PRESENT = 0x00;
    private static final int ET_LEGACY_MASK = 0x10;
    private static final int ET_CONNECTABLE_MASK = 0x01;

    private final BluetoothDevice mDevice;
    private final ScanRecord mScanRecord;
    private final int mEventType, mPrimaryPhy, mSecondaryPhy, mAdvertisingSid, mTxPower, mRssi;
    private final int mPeriodicAdvertisingInterval;
    private final long mTimestampNanos;

    @Deprecated
    public ScanResult(BluetoothDevice device, ScanRecord scanRecord, int rssi,
            long timestampNanos) {
        this(device, (DATA_COMPLETE << 5) | ET_LEGACY_MASK | ET_CONNECTABLE_MASK,
                BluetoothDevice.PHY_LE_1M, PHY_UNUSED, SID_NOT_PRESENT, TX_POWER_NOT_PRESENT,
                rssi, PERIODIC_INTERVAL_NOT_PRESENT, scanRecord, timestampNanos);
    }
    public ScanResult(BluetoothDevice device, int eventType, int primaryPhy, int secondaryPhy,
            int advertisingSid, int txPower, int rssi, int periodicAdvertisingInterval,
            ScanRecord scanRecord, long timestampNanos) {
        mDevice = device;
        mEventType = eventType;
        mPrimaryPhy = primaryPhy;
        mSecondaryPhy = secondaryPhy;
        mAdvertisingSid = advertisingSid;
        mTxPower = txPower;
        mRssi = rssi;
        mPeriodicAdvertisingInterval = periodicAdvertisingInterval;
        mScanRecord = scanRecord;
        mTimestampNanos = timestampNanos;
    }

    public BluetoothDevice getDevice() { return mDevice; }
    public ScanRecord getScanRecord() { return mScanRecord; }
    public int getRssi() { return mRssi; }
    public long getTimestampNanos() { return mTimestampNanos; }
    public boolean isLegacy() { return (mEventType & ET_LEGACY_MASK) != 0; }
    public boolean isConnectable() { return (mEventType & ET_CONNECTABLE_MASK) != 0; }
    public int getDataStatus() { return (mEventType >> 5) & 0x03; }
    public int getPrimaryPhy() { return mPrimaryPhy; }
    public int getSecondaryPhy() { return mSecondaryPhy; }
    public int getAdvertisingSid() { return mAdvertisingSid; }
    public int getTxPower() { return mTxPower; }
    public int getPeriodicAdvertisingInterval() { return mPeriodicAdvertisingInterval; }

    @Override public String toString() {
        return "ScanResult{device=" + mDevice + ", rssi=" + mRssi + "}";
    }
    @Override public int describeContents() { return 0; }
    @Override public void writeToParcel(android.os.Parcel out, int flags) {
        out.writeTypedObject(mDevice, flags);
        out.writeByteArray(mScanRecord != null ? mScanRecord.getBytes() : null);
        out.writeInt(mRssi);
        out.writeLong(mTimestampNanos);
        out.writeInt(mEventType);
        out.writeInt(mPrimaryPhy);
        out.writeInt(mSecondaryPhy);
        out.writeInt(mAdvertisingSid);
        out.writeInt(mTxPower);
        out.writeInt(mPeriodicAdvertisingInterval);
    }
    public static final android.os.Parcelable.Creator<ScanResult> CREATOR =
            new android.os.Parcelable.Creator<ScanResult>() {
                @Override public ScanResult createFromParcel(android.os.Parcel in) {
                    BluetoothDevice device = in.readTypedObject(BluetoothDevice.CREATOR);
                    ScanRecord record = ScanRecord.parseFromBytes(in.createByteArray());
                    int rssi = in.readInt();
                    long time = in.readLong();
                    int eventType = in.readInt();
                    int primary = in.readInt();
                    int secondary = in.readInt();
                    int sid = in.readInt();
                    int txPower = in.readInt();
                    return new ScanResult(device, eventType, primary, secondary, sid, txPower,
                            rssi, in.readInt(), record, time);
                }
                @Override public ScanResult[] newArray(int size) { return new ScanResult[size]; }
            };
}
