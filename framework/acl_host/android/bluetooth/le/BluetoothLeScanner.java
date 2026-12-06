// SPDX-License-Identifier: Apache-2.0
// Provenance: android.bluetooth.le public API as the Bluetooth module lists it (AOSP
// packages/modules/Bluetooth/framework/api/current.txt, Apache-2.0) and as the Android SDK
// documents it. Clean-room boot-classpath shim: the real class lives in an apex module that
// a4l does not load. No GPL-3.0 sources. See docs/bluetooth-scope.md.
package android.bluetooth.le;

import java.util.ArrayList;
import java.util.List;
import org.acl.internal.BluetoothBridge;

/**
 * The LE scanner BluetoothAdapter.getBluetoothLeScanner() returns, over the host's Bluetooth
 * daemon (svc/bluetooth: a BlueZ discovery with an LE filter).
 *
 * <p>Each advertisement of a device that matches the filters is reported with
 * CALLBACK_TYPE_ALL_MATCHES, on the main thread. Filtering is done here, on the fields the
 * daemon reports. Settings are accepted and not applied: the daemon scans as it scans, with no
 * batching and no first-match or match-lost reports. Scans for a PendingIntent are not offered.
 */
public final class BluetoothLeScanner {
    public static final String EXTRA_LIST_SCAN_RESULT = "android.bluetooth.le.extra.LIST_SCAN_RESULT";
    public static final String EXTRA_ERROR_CODE = "android.bluetooth.le.extra.ERROR_CODE";
    public static final String EXTRA_CALLBACK_TYPE = "android.bluetooth.le.extra.CALLBACK_TYPE";

    // A scan is its callback's, whichever scanner object started it.
    private static final java.util.Map<ScanCallback, BluetoothBridge.ScanListener> sScans =
            new java.util.HashMap<>();

    public BluetoothLeScanner() {}

    public void startScan(ScanCallback callback) {
        startScan(null, new ScanSettings.Builder().build(), callback);
    }

    public void startScan(List<ScanFilter> filters, ScanSettings settings,
            final ScanCallback callback) {
        if (callback == null) throw new IllegalArgumentException("callback is null");
        if (settings == null) throw new IllegalArgumentException("settings is null");
        final android.os.Handler main =
                new android.os.Handler(android.os.Looper.getMainLooper());
        final List<ScanFilter> wanted =
                filters != null ? new ArrayList<>(filters) : new ArrayList<ScanFilter>();
        final BluetoothBridge.ScanListener listener = new BluetoothBridge.ScanListener() {
            @Override public void onAdvert(final ScanResult result) {
                boolean matches = wanted.isEmpty();
                for (ScanFilter f : wanted) {
                    if (f != null && f.matches(result)) {
                        matches = true;
                        break;
                    }
                }
                if (!matches) return;
                main.post(new Runnable() {
                    @Override public void run() {
                        synchronized (sScans) {
                            if (!sScans.containsKey(callback)) return;  // stopped meanwhile
                        }
                        callback.onScanResult(ScanSettings.CALLBACK_TYPE_ALL_MATCHES, result);
                    }
                });
            }
        };
        final int failure;
        synchronized (sScans) {
            if (sScans.containsKey(callback)) {
                failure = ScanCallback.SCAN_FAILED_ALREADY_STARTED;
            } else if (BluetoothBridge.addScanListener(listener)) {
                sScans.put(callback, listener);
                return;
            } else {
                failure = ScanCallback.SCAN_FAILED_INTERNAL_ERROR;
            }
        }
        main.post(new Runnable() {
            @Override public void run() { callback.onScanFailed(failure); }
        });
    }

    public int startScan(List<ScanFilter> filters, ScanSettings settings,
            android.app.PendingIntent callbackIntent) {
        return ScanCallback.SCAN_FAILED_FEATURE_UNSUPPORTED;
    }

    public void stopScan(ScanCallback callback) {
        if (callback == null) throw new IllegalArgumentException("callback is null");
        final BluetoothBridge.ScanListener listener;
        synchronized (sScans) {
            listener = sScans.remove(callback);
        }
        if (listener != null) BluetoothBridge.removeScanListener(listener);
    }

    public void stopScan(android.app.PendingIntent callbackIntent) {}

    // Results are not batched, so there are none pending.
    public void flushPendingScanResults(ScanCallback callback) {
        if (callback == null) throw new IllegalArgumentException("callback cannot be null!");
    }
}
