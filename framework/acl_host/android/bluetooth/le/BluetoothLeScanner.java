// SPDX-License-Identifier: Apache-2.0
// Provenance: android.bluetooth.le public API as the Bluetooth module lists it (AOSP
// packages/modules/Bluetooth/framework/api/current.txt, Apache-2.0) and as the Android SDK
// documents it. Clean-room boot-classpath shim: the real class lives in an apex module that
// a4l does not load. No GPL-3.0 sources. See docs/bluetooth-scope.md.
package android.bluetooth.le;

import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import org.acl.internal.BluetoothBridge;

/**
 * The LE scanner BluetoothAdapter.getBluetoothLeScanner() returns, over the host's Bluetooth
 * daemon (svc/bluetooth: a BlueZ discovery with an LE filter).
 *
 * <p>The daemon scans as it scans; what a scan's settings ask for is done here, on the
 * advertisements it reports:
 * <ul>
 * <li>Filters are matched on the fields the daemon reports.
 * <li>CALLBACK_TYPE_ALL_MATCHES reports each advertisement. FIRST_MATCH reports a device when
 *     it is first heard, and again once it has been lost; MATCH_LOST reports it when it has
 *     not been heard for a while (5 s in the aggressive match mode, 10 s in the sticky one).
 * <li>A report delay collects results, the newest of each device, and hands them over
 *     together in onBatchScanResults at that interval.
 * <li>SCAN_MODE_OPPORTUNISTIC starts no scan and is told what other scans hear.
 * </ul>
 * The other scan modes, the PHY and the number of matches are the daemon's and the
 * controller's, and are not applied. Scans for a PendingIntent are not offered. Callbacks
 * come on the main thread.
 */
public final class BluetoothLeScanner {
    public static final String EXTRA_LIST_SCAN_RESULT = "android.bluetooth.le.extra.LIST_SCAN_RESULT";
    public static final String EXTRA_ERROR_CODE = "android.bluetooth.le.extra.ERROR_CODE";
    public static final String EXTRA_CALLBACK_TYPE = "android.bluetooth.le.extra.CALLBACK_TYPE";
    private static final long LOST_AGGRESSIVE_MS = 5000, LOST_STICKY_MS = 10000;

    // A scan is its callback's, whichever scanner object started it.
    private static final Map<ScanCallback, Scan> sScans = new HashMap<>();

    /** One running scan. Its state is the main thread's, but for what onAdvert passes over. */
    private static final class Scan implements BluetoothBridge.ScanListener {
        final ScanCallback callback;
        final List<ScanFilter> filters;
        final ScanSettings settings;
        final boolean passive;
        final android.os.Handler main = new android.os.Handler(android.os.Looper.getMainLooper());
        volatile boolean stopped;
        // FIRST_MATCH and MATCH_LOST: the devices in reach, by address, with the last result
        // and when it came.
        final Map<String, ScanResult> present = new HashMap<>();
        final Map<String, Long> heardAt = new HashMap<>();
        // A report delay: the newest result of each device since the last batch.
        final Map<String, ScanResult> batch = new java.util.LinkedHashMap<>();

        Scan(ScanCallback callback, List<ScanFilter> filters, ScanSettings settings) {
            this.callback = callback;
            this.filters = filters;
            this.settings = settings;
            this.passive = settings.getScanMode() == ScanSettings.SCAN_MODE_OPPORTUNISTIC;
        }

        boolean wants(int callbackType) {
            return (settings.getCallbackType() & callbackType) != 0;
        }
        long lostAfter() {
            return settings.getMatchMode() == ScanSettings.MATCH_MODE_STICKY
                    ? LOST_STICKY_MS : LOST_AGGRESSIVE_MS;
        }

        @Override public void onAdvert(final ScanResult result) {  // the daemon's thread
            boolean matches = filters.isEmpty();
            for (ScanFilter f : filters) {
                if (f != null && f.matches(result)) {
                    matches = true;
                    break;
                }
            }
            if (!matches) return;
            main.post(new Runnable() {
                @Override public void run() { heard(result); }
            });
        }

        void heard(ScanResult result) {
            if (stopped) return;
            final String address = result.getDevice().getAddress();
            if (settings.getCallbackType() == ScanSettings.CALLBACK_TYPE_ALL_MATCHES) {
                if (settings.getReportDelayMillis() > 0) batch.put(address, result);
                else callback.onScanResult(ScanSettings.CALLBACK_TYPE_ALL_MATCHES, result);
                return;
            }
            final boolean first = present.put(address, result) == null;
            heardAt.put(address, android.os.SystemClock.uptimeMillis());
            if (first && wants(ScanSettings.CALLBACK_TYPE_FIRST_MATCH)) {
                callback.onScanResult(ScanSettings.CALLBACK_TYPE_FIRST_MATCH, result);
            }
        }

        final Runnable flush = new Runnable() {
            @Override public void run() {
                if (stopped) return;
                if (!batch.isEmpty()) {
                    final List<ScanResult> results = new ArrayList<>(batch.values());
                    batch.clear();
                    callback.onBatchScanResults(results);
                }
                main.postDelayed(this, settings.getReportDelayMillis());
            }
        };

        final Runnable sweep = new Runnable() {
            @Override public void run() {
                if (stopped) return;
                final long now = android.os.SystemClock.uptimeMillis();
                for (String address : new ArrayList<>(heardAt.keySet())) {
                    if (now - heardAt.get(address) < lostAfter()) continue;
                    heardAt.remove(address);
                    final ScanResult last = present.remove(address);
                    if (wants(ScanSettings.CALLBACK_TYPE_MATCH_LOST)) {
                        callback.onScanResult(ScanSettings.CALLBACK_TYPE_MATCH_LOST, last);
                    }
                }
                main.postDelayed(this, 500);
            }
        };

        boolean start() {
            if (passive) BluetoothBridge.addPassiveScanListener(this);
            else if (!BluetoothBridge.addScanListener(this)) return false;
            if (settings.getCallbackType() != ScanSettings.CALLBACK_TYPE_ALL_MATCHES) {
                main.postDelayed(sweep, 500);
            } else if (settings.getReportDelayMillis() > 0) {
                main.postDelayed(flush, settings.getReportDelayMillis());
            }
            return true;
        }

        void stop() {
            stopped = true;
            if (passive) BluetoothBridge.removePassiveScanListener(this);
            else BluetoothBridge.removeScanListener(this);
        }
    }

    public BluetoothLeScanner() {}

    public void startScan(ScanCallback callback) {
        startScan(null, new ScanSettings.Builder().build(), callback);
    }

    public void startScan(List<ScanFilter> filters, ScanSettings settings,
            final ScanCallback callback) {
        org.acl.internal.BluetoothBridge.need("android.permission.BLUETOOTH_SCAN");
        if (callback == null) throw new IllegalArgumentException("callback is null");
        if (settings == null) throw new IllegalArgumentException("settings is null");
        final Scan scan = new Scan(callback,
                filters != null ? new ArrayList<>(filters) : new ArrayList<ScanFilter>(),
                settings);
        final int failure;
        synchronized (sScans) {
            if (sScans.containsKey(callback)) {
                failure = ScanCallback.SCAN_FAILED_ALREADY_STARTED;
            } else if (scan.start()) {
                sScans.put(callback, scan);
                return;
            } else {
                failure = ScanCallback.SCAN_FAILED_INTERNAL_ERROR;
            }
        }
        scan.main.post(new Runnable() {
            @Override public void run() { callback.onScanFailed(failure); }
        });
    }

    public int startScan(List<ScanFilter> filters, ScanSettings settings,
            android.app.PendingIntent callbackIntent) {
        return ScanCallback.SCAN_FAILED_FEATURE_UNSUPPORTED;
    }

    public void stopScan(ScanCallback callback) {
        if (callback == null) throw new IllegalArgumentException("callback is null");
        final Scan scan;
        synchronized (sScans) {
            scan = sScans.remove(callback);
        }
        if (scan != null) scan.stop();
    }

    public void stopScan(android.app.PendingIntent callbackIntent) {}

    // What a report delay has collected is handed over now.
    public void flushPendingScanResults(ScanCallback callback) {
        if (callback == null) throw new IllegalArgumentException("callback cannot be null!");
        final Scan scan;
        synchronized (sScans) {
            scan = sScans.get(callback);
        }
        if (scan == null) return;
        scan.main.post(new Runnable() {
            @Override public void run() {
                if (scan.stopped || scan.batch.isEmpty()) return;
                final List<ScanResult> results = new ArrayList<>(scan.batch.values());
                scan.batch.clear();
                scan.callback.onBatchScanResults(results);
            }
        });
    }
}
