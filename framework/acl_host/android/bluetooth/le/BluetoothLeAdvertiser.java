// SPDX-License-Identifier: Apache-2.0
// Provenance: android.bluetooth.le public API as the Bluetooth module lists it (AOSP
// packages/modules/Bluetooth/framework/api/current.txt, Apache-2.0) and as the Android SDK
// documents it. Clean-room boot-classpath shim: the real class lives in an apex module that
// a4l does not load. No GPL-3.0 sources. See docs/bluetooth-scope.md.
package android.bluetooth.le;

/**
 * The LE advertiser BluetoothAdapter.getBluetoothLeAdvertiser() returns.
 *
 * <p>a4l does not advertise yet. A request is answered through its callback with
 * ADVERTISE_FAILED_FEATURE_UNSUPPORTED, on the main thread, as Android answers on a
 * controller that cannot advertise. Advertising sets are not offered.
 */
public final class BluetoothLeAdvertiser {
    public BluetoothLeAdvertiser() {}

    public void startAdvertising(AdvertiseSettings settings, AdvertiseData advertiseData,
            AdvertiseCallback callback) {
        startAdvertising(settings, advertiseData, null, callback);
    }
    public void startAdvertising(AdvertiseSettings settings, AdvertiseData advertiseData,
            AdvertiseData scanResponse, final AdvertiseCallback callback) {
        if (callback == null) throw new IllegalArgumentException("callback cannot be null");
        new android.os.Handler(android.os.Looper.getMainLooper()).post(new Runnable() {
            @Override public void run() {
                callback.onStartFailure(AdvertiseCallback.ADVERTISE_FAILED_FEATURE_UNSUPPORTED);
            }
        });
    }
    public void stopAdvertising(AdvertiseCallback callback) {
        if (callback == null) throw new IllegalArgumentException("callback cannot be null");
    }
}
