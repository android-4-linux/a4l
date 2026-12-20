// SPDX-License-Identifier: Apache-2.0
// Provenance: clean-room android.net.wifi.WifiScanner; the names and the listeners' methods,
// from AOSP (API 33, Apache-2.0). No GPL-3.0 sources.
package android.net.wifi;

/**
 * The system apps' Wi-Fi scanner. a4l does not scan (see WifiManager.startScan), so there is
 * none: getSystemService answers null, and no object of this class is ever made. The class is
 * here for code that casts that answer to it, which without the class is a
 * NoClassDefFoundError also for null. Play services does. Its location service also makes its
 * listener before it looks for the scanner, so the listeners are here too.
 */
public final class WifiScanner {
    private WifiScanner() {}

    /** The result of a scan. There is none. */
    public static final class ScanData {
        private ScanData() {}
    }

    public interface ActionListener {
        void onSuccess();

        void onFailure(int reason, String description);
    }

    public interface ScanListener extends ActionListener {
        void onPeriodChanged(int periodInMs);

        void onResults(ScanData[] results);

        void onFullResult(ScanResult fullScanResult);
    }
}
