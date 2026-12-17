// SPDX-License-Identifier: Apache-2.0
// Provenance: clean-room android.net.wifi.WifiScanner; the name alone, from AOSP
// (API 33, Apache-2.0). No GPL-3.0 sources.
package android.net.wifi;

/**
 * The system apps' Wi-Fi scanner. a4l does not scan (see WifiManager.startScan), so there is
 * none: getSystemService answers null, and no object of this class is ever made. The class is
 * here for code that casts that answer to it, which without the class is a
 * NoClassDefFoundError also for null. Play services does.
 */
public final class WifiScanner {
    private WifiScanner() {}
}
