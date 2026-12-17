// SPDX-License-Identifier: Apache-2.0
// Provenance: clean-room android.safetycenter.SafetyCenterManager; the name alone, from AOSP
// (API 33, Apache-2.0). No GPL-3.0 sources.
package android.safetycenter;

/**
 * The "Security & privacy" screen of Android's Settings, which a4l does not have:
 * getSystemService answers null, and no object of this class is ever made. See
 * android.net.wifi.WifiScanner for why the class is here.
 */
public final class SafetyCenterManager {
    private SafetyCenterManager() {}
}
