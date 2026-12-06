// SPDX-License-Identifier: Apache-2.0
// Provenance: android.bluetooth.le public API as the Bluetooth module lists it (AOSP
// packages/modules/Bluetooth/framework/api/current.txt, Apache-2.0) and as the Android SDK
// documents it. Clean-room boot-classpath shim: the real class lives in an apex module that
// a4l does not load. No GPL-3.0 sources. See docs/bluetooth-scope.md.
// The advertising data format is the Bluetooth Core Specification's (Supplement, Part A).
package android.bluetooth.le;

import android.os.ParcelUuid;
import android.util.SparseArray;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.UUID;

/** The advertising data of a scan result, parsed: a sequence of length, type, data. */
public final class ScanRecord {
    public static final int DATA_TYPE_NONE = -1;
    public static final int DATA_TYPE_FLAGS = 0x01;
    public static final int DATA_TYPE_SERVICE_UUIDS_16_BIT_PARTIAL = 0x02;
    public static final int DATA_TYPE_SERVICE_UUIDS_16_BIT_COMPLETE = 0x03;
    public static final int DATA_TYPE_SERVICE_UUIDS_32_BIT_PARTIAL = 0x04;
    public static final int DATA_TYPE_SERVICE_UUIDS_32_BIT_COMPLETE = 0x05;
    public static final int DATA_TYPE_SERVICE_UUIDS_128_BIT_PARTIAL = 0x06;
    public static final int DATA_TYPE_SERVICE_UUIDS_128_BIT_COMPLETE = 0x07;
    public static final int DATA_TYPE_LOCAL_NAME_SHORT = 0x08;
    public static final int DATA_TYPE_LOCAL_NAME_COMPLETE = 0x09;
    public static final int DATA_TYPE_TX_POWER_LEVEL = 0x0A;
    public static final int DATA_TYPE_CLASS_OF_DEVICE = 0x0D;
    public static final int DATA_TYPE_SIMPLE_PAIRING_HASH_C = 0x0E;
    public static final int DATA_TYPE_SIMPLE_PAIRING_RANDOMIZER_R = 0x0F;
    public static final int DATA_TYPE_DEVICE_ID = 0x10;
    public static final int DATA_TYPE_SECURITY_MANAGER_OUT_OF_BAND_FLAGS = 0x11;
    public static final int DATA_TYPE_SLAVE_CONNECTION_INTERVAL_RANGE = 0x12;
    public static final int DATA_TYPE_SERVICE_SOLICITATION_UUIDS_16_BIT = 0x14;
    public static final int DATA_TYPE_SERVICE_SOLICITATION_UUIDS_128_BIT = 0x15;
    public static final int DATA_TYPE_SERVICE_DATA_16_BIT = 0x16;
    public static final int DATA_TYPE_PUBLIC_TARGET_ADDRESS = 0x17;
    public static final int DATA_TYPE_RANDOM_TARGET_ADDRESS = 0x18;
    public static final int DATA_TYPE_APPEARANCE = 0x19;
    public static final int DATA_TYPE_ADVERTISING_INTERVAL = 0x1A;
    public static final int DATA_TYPE_LE_BLUETOOTH_DEVICE_ADDRESS = 0x1B;
    public static final int DATA_TYPE_LE_ROLE = 0x1C;
    public static final int DATA_TYPE_SIMPLE_PAIRING_HASH_C_256 = 0x1D;
    public static final int DATA_TYPE_SIMPLE_PAIRING_RANDOMIZER_R_256 = 0x1E;
    public static final int DATA_TYPE_SERVICE_SOLICITATION_UUIDS_32_BIT = 0x1F;
    public static final int DATA_TYPE_SERVICE_DATA_32_BIT = 0x20;
    public static final int DATA_TYPE_SERVICE_DATA_128_BIT = 0x21;
    public static final int DATA_TYPE_LE_SECURE_CONNECTIONS_CONFIRMATION_VALUE = 0x22;
    public static final int DATA_TYPE_LE_SECURE_CONNECTIONS_RANDOM_VALUE = 0x23;
    public static final int DATA_TYPE_URI = 0x24;
    public static final int DATA_TYPE_INDOOR_POSITIONING = 0x25;
    public static final int DATA_TYPE_TRANSPORT_DISCOVERY_DATA = 0x26;
    public static final int DATA_TYPE_LE_SUPPORTED_FEATURES = 0x27;
    public static final int DATA_TYPE_CHANNEL_MAP_UPDATE_INDICATION = 0x28;
    public static final int DATA_TYPE_PB_ADV = 0x29;
    public static final int DATA_TYPE_MESH_MESSAGE = 0x2A;
    public static final int DATA_TYPE_MESH_BEACON = 0x2B;
    public static final int DATA_TYPE_BIG_INFO = 0x2C;
    public static final int DATA_TYPE_BROADCAST_CODE = 0x2D;
    public static final int DATA_TYPE_RESOLVABLE_SET_IDENTIFIER = 0x2E;
    public static final int DATA_TYPE_ADVERTISING_INTERVAL_LONG = 0x2F;
    public static final int DATA_TYPE_3D_INFORMATION_DATA = 0x3D;
    public static final int DATA_TYPE_MANUFACTURER_SPECIFIC_DATA = 0xFF;

    private int mAdvertiseFlags = -1;
    private int mTxPowerLevel = Integer.MIN_VALUE;
    private String mDeviceName;
    private final List<ParcelUuid> mServiceUuids = new ArrayList<>();
    private final List<ParcelUuid> mServiceSolicitationUuids = new ArrayList<>();
    private final SparseArray<byte[]> mManufacturerSpecificData = new SparseArray<>();
    private final Map<ParcelUuid, byte[]> mServiceData = new HashMap<>();
    private final Map<Integer, byte[]> mAdvertisingDataMap = new HashMap<>();
    private final byte[] mBytes;

    private ScanRecord(byte[] bytes) { mBytes = bytes; }

    public int getAdvertiseFlags() { return mAdvertiseFlags; }
    /** The service UUIDs, or null where the record names none. */
    public List<ParcelUuid> getServiceUuids() {
        return mServiceUuids.isEmpty() ? null : mServiceUuids;
    }
    public List<ParcelUuid> getServiceSolicitationUuids() { return mServiceSolicitationUuids; }
    public SparseArray<byte[]> getManufacturerSpecificData() { return mManufacturerSpecificData; }
    public byte[] getManufacturerSpecificData(int manufacturerId) {
        return mManufacturerSpecificData.get(manufacturerId);
    }
    public Map<ParcelUuid, byte[]> getServiceData() { return mServiceData; }
    public byte[] getServiceData(ParcelUuid serviceDataUuid) {
        return serviceDataUuid == null ? null : mServiceData.get(serviceDataUuid);
    }
    public int getTxPowerLevel() { return mTxPowerLevel; }
    public String getDeviceName() { return mDeviceName; }
    public Map<Integer, byte[]> getAdvertisingDataMap() { return mAdvertisingDataMap; }
    public byte[] getBytes() { return mBytes; }

    // A UUID of 2, 4 or 16 bytes, little-endian, at offset. The short forms are offsets into
    // the Bluetooth base UUID.
    private static ParcelUuid uuidAt(byte[] b, int offset, int length) {
        if (length == 16) {
            long lsb = 0, msb = 0;
            for (int i = 0; i < 8; i++) lsb |= (b[offset + i] & 0xFFL) << (8 * i);
            for (int i = 0; i < 8; i++) msb |= (b[offset + 8 + i] & 0xFFL) << (8 * i);
            return new ParcelUuid(new UUID(msb, lsb));
        }
        long v = 0;
        for (int i = 0; i < length; i++) v |= (b[offset + i] & 0xFFL) << (8 * i);
        return new ParcelUuid(new UUID((v << 32) | 0x1000L, 0x800000805F9B34FBL));
    }

    private static byte[] slice(byte[] b, int offset, int length) {
        final byte[] out = new byte[length];
        System.arraycopy(b, offset, out, 0, length);
        return out;
    }

    /**
     * Parse advertising data. A structure that runs past the end, or a zero length, ends the
     * record: what was read before it stands. Null for null.
     *
     * @hide
     */
    public static ScanRecord parseFromBytes(byte[] scanRecord) {
        if (scanRecord == null) return null;
        final ScanRecord r = new ScanRecord(scanRecord);
        int pos = 0;
        while (pos < scanRecord.length) {
            final int length = scanRecord[pos++] & 0xFF;
            if (length == 0 || pos + length > scanRecord.length) break;
            final int type = scanRecord[pos] & 0xFF;
            final int data = pos + 1;
            final int n = length - 1;
            pos += length;
            r.mAdvertisingDataMap.put(type, slice(scanRecord, data, n));
            switch (type) {
                case DATA_TYPE_FLAGS:
                    if (n >= 1) r.mAdvertiseFlags = scanRecord[data] & 0xFF;
                    break;
                case DATA_TYPE_SERVICE_UUIDS_16_BIT_PARTIAL:
                case DATA_TYPE_SERVICE_UUIDS_16_BIT_COMPLETE:
                    for (int i = 0; i + 2 <= n; i += 2) {
                        r.mServiceUuids.add(uuidAt(scanRecord, data + i, 2));
                    }
                    break;
                case DATA_TYPE_SERVICE_UUIDS_32_BIT_PARTIAL:
                case DATA_TYPE_SERVICE_UUIDS_32_BIT_COMPLETE:
                    for (int i = 0; i + 4 <= n; i += 4) {
                        r.mServiceUuids.add(uuidAt(scanRecord, data + i, 4));
                    }
                    break;
                case DATA_TYPE_SERVICE_UUIDS_128_BIT_PARTIAL:
                case DATA_TYPE_SERVICE_UUIDS_128_BIT_COMPLETE:
                    for (int i = 0; i + 16 <= n; i += 16) {
                        r.mServiceUuids.add(uuidAt(scanRecord, data + i, 16));
                    }
                    break;
                case DATA_TYPE_SERVICE_SOLICITATION_UUIDS_16_BIT:
                    for (int i = 0; i + 2 <= n; i += 2) {
                        r.mServiceSolicitationUuids.add(uuidAt(scanRecord, data + i, 2));
                    }
                    break;
                case DATA_TYPE_SERVICE_SOLICITATION_UUIDS_32_BIT:
                    for (int i = 0; i + 4 <= n; i += 4) {
                        r.mServiceSolicitationUuids.add(uuidAt(scanRecord, data + i, 4));
                    }
                    break;
                case DATA_TYPE_SERVICE_SOLICITATION_UUIDS_128_BIT:
                    for (int i = 0; i + 16 <= n; i += 16) {
                        r.mServiceSolicitationUuids.add(uuidAt(scanRecord, data + i, 16));
                    }
                    break;
                case DATA_TYPE_LOCAL_NAME_SHORT:
                case DATA_TYPE_LOCAL_NAME_COMPLETE:
                    r.mDeviceName = new String(scanRecord, data, n,
                            java.nio.charset.StandardCharsets.UTF_8);
                    break;
                case DATA_TYPE_TX_POWER_LEVEL:
                    if (n >= 1) r.mTxPowerLevel = scanRecord[data];
                    break;
                case DATA_TYPE_SERVICE_DATA_16_BIT:
                case DATA_TYPE_SERVICE_DATA_32_BIT:
                case DATA_TYPE_SERVICE_DATA_128_BIT: {
                    final int u = type == DATA_TYPE_SERVICE_DATA_16_BIT ? 2
                            : type == DATA_TYPE_SERVICE_DATA_32_BIT ? 4 : 16;
                    if (n >= u) {
                        r.mServiceData.put(uuidAt(scanRecord, data, u),
                                slice(scanRecord, data + u, n - u));
                    }
                    break;
                }
                case DATA_TYPE_MANUFACTURER_SPECIFIC_DATA:
                    if (n >= 2) {
                        final int id = (scanRecord[data] & 0xFF)
                                | ((scanRecord[data + 1] & 0xFF) << 8);
                        r.mManufacturerSpecificData.put(id, slice(scanRecord, data + 2, n - 2));
                    }
                    break;
                default:
                    break;
            }
        }
        return r;
    }
}
