// SPDX-License-Identifier: Apache-2.0
// Provenance: clean-room android.net.wifi.ScanResult; public field/type surface from
// AOSP android.jar (API 33) stubs (Apache-2.0). a4l performs no scans, so this type
// exists so scan-result APIs compile and iterate over an empty list. No GPL-3.0 sources.
package android.net.wifi;

/**
 * One access point from a Wi-Fi scan. a4l does not drive the host's wireless device,
 * so {@link WifiManager#getScanResults()} is always empty and no instance of this type
 * is produced; it exists so apps that reference the scan API keep resolving.
 */
public class ScanResult implements android.os.Parcelable {
    /** Network name (SSID). */
    public String SSID;
    /** Access point hardware address. */
    public String BSSID;
    /** Capability string, e.g. "[WPA2-PSK-CCMP][ESS]". */
    public String capabilities;
    /** Signal strength in dBm. */
    public int level;
    /** Channel frequency in MHz. */
    public int frequency;
    /** Microsecond timestamp of the observation. */
    public long timestamp;
    /** Channel width, one of the CHANNEL_WIDTH values. */
    public int channelWidth;

    /** Center of the channel, and of its second part, in MHz; 0 where not known. */
    public int centerFreq0;
    public int centerFreq1;
    /** Passpoint names; empty for a network that is none, as here. */
    public CharSequence operatorFriendlyName = "";
    public CharSequence venueName = "";

    public boolean is80211mcResponder() { return false; }
    public boolean isPasspointNetwork() { return false; }

    public static final int CHANNEL_WIDTH_20MHZ = 0;
    public static final int WIFI_STANDARD_UNKNOWN = 0;
    public static final int WIFI_STANDARD_LEGACY = 1;
    public static final int WIFI_STANDARD_11N = 4;
    public static final int WIFI_STANDARD_11AC = 5;
    public static final int WIFI_STANDARD_11AX = 6;

    /** One information element of an access point's beacon. */
    public static class InformationElement implements android.os.Parcelable {
        private final int id;
        private final int idExt;
        private final byte[] bytes;

        public InformationElement(int id, int idExt, byte[] bytes) {
            this.id = id;
            this.idExt = idExt;
            this.bytes = bytes != null ? bytes.clone() : new byte[0];
        }

        public InformationElement(InformationElement e) { this(e.id, e.idExt, e.bytes); }

        public int getId() { return id; }
        @Override public int describeContents() { return 0; }
        @Override public void writeToParcel(android.os.Parcel out, int flags) {
            out.writeInt(id);
            out.writeInt(idExt);
            out.writeByteArray(bytes);
        }
        public static final android.os.Parcelable.Creator<InformationElement> CREATOR =
                new android.os.Parcelable.Creator<InformationElement>() {
            @Override public InformationElement createFromParcel(android.os.Parcel in) {
                final int i = in.readInt();
                final int x = in.readInt();
                return new InformationElement(i, x, in.createByteArray());
            }
            @Override public InformationElement[] newArray(int n) { return new InformationElement[n]; }
        };
        public int getIdExt() { return idExt; }
        public java.nio.ByteBuffer getBytes() {
            return java.nio.ByteBuffer.wrap(bytes).asReadOnlyBuffer();
        }
    }

    public ScanResult() {}

    public String getSsid() { return SSID; }
    public String getBssid() { return BSSID; }
    /** The beacon's information elements. a4l reads no beacon, so there are none. */
    public java.util.List<InformationElement> getInformationElements() {
        return java.util.Collections.emptyList();
    }
    public int getWifiStandard() { return WIFI_STANDARD_UNKNOWN; }

    @Override public String toString() {
        return "ScanResult{SSID=" + SSID + ", BSSID=" + BSSID + ", level=" + level
                + ", frequency=" + frequency + "}";
    }

    public static final int UNSPECIFIED = -1;
    public static final int WIFI_BAND_24_GHZ = 1;
    public static final int WIFI_BAND_5_GHZ = 2;
    public static final int WIFI_BAND_6_GHZ = 8;
    public static final int WIFI_BAND_60_GHZ = 16;

    public ScanResult(ScanResult o) {
        SSID = o.SSID;
        BSSID = o.BSSID;
        capabilities = o.capabilities;
        level = o.level;
        frequency = o.frequency;
        timestamp = o.timestamp;
        channelWidth = o.channelWidth;
        centerFreq0 = o.centerFreq0;
        centerFreq1 = o.centerFreq1;
        operatorFriendlyName = o.operatorFriendlyName;
        venueName = o.venueName;
    }

    public WifiSsid getWifiSsid() {
        return SSID == null ? null
                : new WifiSsid(SSID.getBytes(java.nio.charset.StandardCharsets.UTF_8));
    }
    public android.net.MacAddress getApMldMacAddress() { return null; }
    public int getApMloLinkId() { return MloLink.INVALID_MLO_LINK_ID; }
    public java.util.List<MloLink> getAffiliatedMloLinks() {
        return java.util.Collections.emptyList();
    }
    /** WifiInfo.SECURITY_TYPE values, as far as `capabilities` names them. */
    public int[] getSecurityTypes() {
        if (capabilities == null) return new int[0];
        if (capabilities.contains("SAE")) return new int[] {4};
        if (capabilities.contains("PSK")) return new int[] {2};
        if (capabilities.contains("WEP")) return new int[] {1};
        if (capabilities.contains("EAP")) return new int[] {3};
        return new int[] {0};
    }

    /** The center of a channel by its number, or UNSPECIFIED where the band has none such. */
    public static int convertChannelToFrequencyMhzIfSupported(int channel, int band) {
        switch (band) {
            case WIFI_BAND_24_GHZ:
                if (channel == 14) return 2484;
                return channel >= 1 && channel <= 13 ? 2407 + 5 * channel : UNSPECIFIED;
            case WIFI_BAND_5_GHZ:
                return channel >= 32 && channel <= 177 ? 5000 + 5 * channel : UNSPECIFIED;
            case WIFI_BAND_6_GHZ:
                if (channel == 2) return 5935;
                return channel >= 1 && channel <= 233 ? 5950 + 5 * channel : UNSPECIFIED;
            case WIFI_BAND_60_GHZ:
                return channel >= 1 && channel <= 6 ? 56160 + 2160 * channel : UNSPECIFIED;
            default:
                throw new IllegalArgumentException("band " + band);
        }
    }
    public static int convertFrequencyMhzToChannelIfSupported(int mhz) {
        if (mhz == 2484) return 14;
        if (mhz >= 2412 && mhz <= 2472) return (mhz - 2407) / 5;
        if (mhz >= 5160 && mhz <= 5885) return (mhz - 5000) / 5;
        if (mhz == 5935) return 2;
        if (mhz >= 5955 && mhz <= 7115) return (mhz - 5950) / 5;
        if (mhz >= 58320 && mhz <= 69120) return (mhz - 56160) / 2160;
        return UNSPECIFIED;
    }

    @Override public int describeContents() { return 0; }
    @Override public void writeToParcel(android.os.Parcel out, int flags) {
        out.writeString(SSID);
        out.writeString(BSSID);
        out.writeString(capabilities);
        out.writeInt(level);
        out.writeInt(frequency);
        out.writeLong(timestamp);
        out.writeInt(channelWidth);
        out.writeInt(centerFreq0);
        out.writeInt(centerFreq1);
    }
    public static final android.os.Parcelable.Creator<ScanResult> CREATOR =
            new android.os.Parcelable.Creator<ScanResult>() {
        @Override public ScanResult createFromParcel(android.os.Parcel in) {
            final ScanResult r = new ScanResult();
            r.SSID = in.readString();
            r.BSSID = in.readString();
            r.capabilities = in.readString();
            r.level = in.readInt();
            r.frequency = in.readInt();
            r.timestamp = in.readLong();
            r.channelWidth = in.readInt();
            r.centerFreq0 = in.readInt();
            r.centerFreq1 = in.readInt();
            return r;
        }
        @Override public ScanResult[] newArray(int n) { return new ScanResult[n]; }
    };
}
