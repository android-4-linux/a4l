// SPDX-License-Identifier: Apache-2.0
// Provenance: clean-room android.net.wifi.rtt.WifiRttManager; the name alone, from AOSP
// (API 33, Apache-2.0). No GPL-3.0 sources.
package android.net.wifi.rtt;

/**
 * Distance to Wi-Fi access points. a4l does not measure it: getSystemService answers null, as
 * on a device without the hardware, and no object of this class is ever made. See WifiScanner
 * for why the class is here.
 */
public final class WifiRttManager {
    private WifiRttManager() {}
}
