// SPDX-License-Identifier: Apache-2.0
// Provenance: clean-room android.net.wifi.WifiNetworkSuggestion; public type surface from AOSP android.jar (API 33) stubs
// (Apache-2.0). No GPL-3.0 sources.
package android.net.wifi;

/** A network an app suggests. WifiManager.addNetworkSuggestions takes none. */
public final class WifiNetworkSuggestion implements android.os.Parcelable {
    private String ssid, passphrase;
    private android.net.MacAddress bssid;
    private int priority = -1;
    private boolean hidden, metered, interaction;

    private WifiNetworkSuggestion() {}

    public String getSsid() { return ssid; }
    public WifiSsid getWifiSsid() {
        return ssid == null ? null
                : new WifiSsid(ssid.getBytes(java.nio.charset.StandardCharsets.UTF_8));
    }
    public android.net.MacAddress getBssid() { return bssid; }
    public String getPassphrase() { return passphrase; }
    public int getPriority() { return priority; }
    public boolean isHiddenSsid() { return hidden; }
    public boolean isMetered() { return metered; }
    public boolean isAppInteractionRequired() { return interaction; }
    public boolean isUserInteractionRequired() { return false; }
    public boolean isInitialAutojoinEnabled() { return true; }
    public boolean isCredentialSharedWithUser() { return true; }
    public boolean isEnhancedOpen() { return false; }
    public boolean isUntrusted() { return false; }
    public boolean isRestricted() { return false; }
    public boolean isCarrierMerged() { return false; }
    public int getPriorityGroup() { return 0; }
    public int getSubscriptionId() { return -1; }
    public android.os.ParcelUuid getSubscriptionGroup() { return null; }
    public int getMacRandomizationSetting() { return 0; }

    public static final class Builder {
        private final WifiNetworkSuggestion s = new WifiNetworkSuggestion();
        public Builder() {}
        public Builder setSsid(String ssid) { s.ssid = ssid; return this; }
        public Builder setBssid(android.net.MacAddress bssid) { s.bssid = bssid; return this; }
        public Builder setWpa2Passphrase(String p) { s.passphrase = p; return this; }
        public Builder setWpa3Passphrase(String p) { s.passphrase = p; return this; }
        public Builder setWifiSsid(WifiSsid ssid) {
            s.ssid = new String(ssid.getBytes(), java.nio.charset.StandardCharsets.UTF_8);
            return this;
        }
        public Builder setWapiPassphrase(String p) { s.passphrase = p; return this; }
        public Builder setUntrusted(boolean on) { return this; }
        public Builder setRestricted(boolean on) { return this; }
        public Builder setCarrierMerged(boolean on) { return this; }
        public Builder setIsWpa3SaeH2eOnlyModeEnabled(boolean on) { return this; }
        public Builder setMacRandomizationSetting(int setting) { return this; }
        public Builder setPriorityGroup(int group) { return this; }
        public Builder setSubscriptionId(int id) { return this; }
        public Builder setSubscriptionGroup(android.os.ParcelUuid group) { return this; }
        public Builder setIsEnhancedOpen(boolean on) { return this; }
        public Builder setIsHiddenSsid(boolean on) { s.hidden = on; return this; }
        public Builder setIsMetered(boolean on) { s.metered = on; return this; }
        public Builder setIsAppInteractionRequired(boolean on) {
            s.interaction = on;
            return this;
        }
        public Builder setIsUserInteractionRequired(boolean on) { return this; }
        public Builder setIsInitialAutojoinEnabled(boolean on) { return this; }
        public Builder setCredentialSharedWithUser(boolean on) { return this; }
        public Builder setPriority(int priority) { s.priority = priority; return this; }
        public WifiNetworkSuggestion build() {
            if (s.ssid == null) throw new IllegalStateException("no SSID");
            return s;
        }
    }

    @Override public int describeContents() { return 0; }
    @Override public void writeToParcel(android.os.Parcel out, int flags) {
        out.writeString(ssid);
        out.writeString(passphrase);
        out.writeInt(priority);
    }
    public static final android.os.Parcelable.Creator<WifiNetworkSuggestion> CREATOR =
            new android.os.Parcelable.Creator<WifiNetworkSuggestion>() {
        @Override public WifiNetworkSuggestion createFromParcel(android.os.Parcel in) {
            final WifiNetworkSuggestion s = new WifiNetworkSuggestion();
            s.ssid = in.readString();
            s.passphrase = in.readString();
            s.priority = in.readInt();
            return s;
        }
        @Override public WifiNetworkSuggestion[] newArray(int n) { return new WifiNetworkSuggestion[n]; }
    };
}
