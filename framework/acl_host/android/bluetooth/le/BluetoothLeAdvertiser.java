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
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import org.acl.internal.BluetoothBridge;

/**
 * The LE advertiser BluetoothAdapter.getBluetoothLeAdvertiser() returns, over the host's
 * Bluetooth daemon (svc/bluetooth: an advertisement registered with BlueZ's
 * LEAdvertisingManager1).
 *
 * <p>The daemon builds the packets: the advertisement and the scan response are given to it
 * as one set of fields, and it decides which goes where. The mode and the transmit power level
 * are its own. Advertising sets are not offered. Callbacks come on the main thread.
 */
public final class BluetoothLeAdvertiser {
    // An advertisement is its callback's, whichever advertiser object started it.
    private static final Map<AdvertiseCallback, Long> sAdvertising = new HashMap<>();

    public BluetoothLeAdvertiser() {}

    public void startAdvertising(AdvertiseSettings settings, AdvertiseData advertiseData,
            AdvertiseCallback callback) {
        startAdvertising(settings, advertiseData, null, callback);
    }

    private static void collect(AdvertiseData d, List<String> uuids, List<String> solicit,
            Map<Integer, byte[]> maker, Map<String, byte[]> serviceData) {
        if (d == null) return;
        for (ParcelUuid u : d.getServiceUuids()) {
            if (!uuids.contains(u.toString())) uuids.add(u.toString());
        }
        for (ParcelUuid u : d.getServiceSolicitationUuids()) {
            if (!solicit.contains(u.toString())) solicit.add(u.toString());
        }
        final SparseArray<byte[]> m = d.getManufacturerSpecificData();
        for (int i = 0; i < m.size(); i++) maker.put(m.keyAt(i), m.valueAt(i));
        for (Map.Entry<ParcelUuid, byte[]> e : d.getServiceData().entrySet()) {
            serviceData.put(e.getKey().toString(), e.getValue());
        }
    }

    public void startAdvertising(final AdvertiseSettings settings, AdvertiseData advertiseData,
            AdvertiseData scanResponse, final AdvertiseCallback callback) {
        org.acl.internal.BluetoothBridge.need("android.permission.BLUETOOTH_ADVERTISE");
        if (callback == null) throw new IllegalArgumentException("callback cannot be null");
        if (settings == null) throw new IllegalArgumentException("settings cannot be null");
        final android.os.Handler main =
                new android.os.Handler(android.os.Looper.getMainLooper());
        final List<String> uuids = new ArrayList<>(), solicit = new ArrayList<>();
        final Map<Integer, byte[]> maker = new LinkedHashMap<>();
        final Map<String, byte[]> serviceData = new LinkedHashMap<>();
        collect(advertiseData, uuids, solicit, maker, serviceData);
        collect(scanResponse, uuids, solicit, maker, serviceData);
        final int[] makerIds = new int[maker.size()];
        final byte[][] makerData = new byte[maker.size()][];
        int i = 0;
        for (Map.Entry<Integer, byte[]> e : maker.entrySet()) {
            makerIds[i] = e.getKey();
            makerData[i++] = e.getValue();
        }
        final boolean name = (advertiseData != null && advertiseData.getIncludeDeviceName())
                || (scanResponse != null && scanResponse.getIncludeDeviceName());
        final boolean txPower =
                (advertiseData != null && advertiseData.getIncludeTxPowerLevel())
                        || (scanResponse != null && scanResponse.getIncludeTxPowerLevel());
        final int failure;
        synchronized (sAdvertising) {
            if (sAdvertising.containsKey(callback)) {
                failure = AdvertiseCallback.ADVERTISE_FAILED_ALREADY_STARTED;
            } else {
                final long id = BluetoothBridge.advertiseStart(settings.isConnectable(),
                        (settings.getTimeout() + 999) / 1000, name, txPower,
                        uuids.toArray(new String[0]), solicit.toArray(new String[0]), makerIds,
                        makerData, serviceData.keySet().toArray(new String[0]),
                        serviceData.values().toArray(new byte[0][]),
                        new BluetoothBridge.AdvertiseReply() {
                            @Override public void done(final int error) {
                                if (error != 0) {
                                    synchronized (sAdvertising) {
                                        sAdvertising.remove(callback);
                                    }
                                }
                                main.post(new Runnable() {
                                    @Override public void run() {
                                        if (error == 0) callback.onStartSuccess(settings);
                                        else callback.onStartFailure(error);
                                    }
                                });
                            }
                        });
                if (id != 0) {
                    sAdvertising.put(callback, id);
                    return;
                }
                // No daemon, or no adapter: there is nothing to advertise with.
                failure = AdvertiseCallback.ADVERTISE_FAILED_FEATURE_UNSUPPORTED;
            }
        }
        main.post(new Runnable() {
            @Override public void run() { callback.onStartFailure(failure); }
        });
    }

    public void stopAdvertising(AdvertiseCallback callback) {
        if (callback == null) throw new IllegalArgumentException("callback cannot be null");
        final Long id;
        synchronized (sAdvertising) {
            id = sAdvertising.remove(callback);
        }
        if (id != null) BluetoothBridge.advertiseStop(id);
    }
}
