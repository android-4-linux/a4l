// SPDX-License-Identifier: Apache-2.0
// Provenance: android.bluetooth.le public API as the Bluetooth module lists it (AOSP
// packages/modules/Bluetooth/framework/api/current.txt, Apache-2.0) and as the Android SDK
// documents it. Clean-room boot-classpath shim: the real class lives in an apex module that
// a4l does not load. No GPL-3.0 sources. See docs/bluetooth-scope.md.
package android.bluetooth.le;

/** How to scan and how to report. BluetoothLeScanner says which of these it applies. */
public final class ScanSettings implements android.os.Parcelable {
    public static final int SCAN_MODE_OPPORTUNISTIC = -1;
    public static final int SCAN_MODE_LOW_POWER = 0;
    public static final int SCAN_MODE_BALANCED = 1;
    public static final int SCAN_MODE_LOW_LATENCY = 2;
    public static final int CALLBACK_TYPE_ALL_MATCHES = 1;
    public static final int CALLBACK_TYPE_FIRST_MATCH = 2;
    public static final int CALLBACK_TYPE_MATCH_LOST = 4;
    public static final int MATCH_MODE_AGGRESSIVE = 1;
    public static final int MATCH_MODE_STICKY = 2;
    public static final int MATCH_NUM_ONE_ADVERTISEMENT = 1;
    public static final int MATCH_NUM_FEW_ADVERTISEMENT = 2;
    public static final int MATCH_NUM_MAX_ADVERTISEMENT = 3;
    public static final int PHY_LE_ALL_SUPPORTED = 255;
    private static final int SCAN_RESULT_TYPE_FULL = 0;

    private final int mScanMode, mCallbackType, mMatchMode, mNumOfMatches, mPhy;
    private final long mReportDelayMillis;
    private final boolean mLegacy;

    private ScanSettings(int scanMode, int callbackType, long reportDelayMillis, int matchMode,
            int numOfMatches, boolean legacy, int phy) {
        mScanMode = scanMode;
        mCallbackType = callbackType;
        mReportDelayMillis = reportDelayMillis;
        mMatchMode = matchMode;
        mNumOfMatches = numOfMatches;
        mLegacy = legacy;
        mPhy = phy;
    }
    public int getScanMode() { return mScanMode; }
    public int getCallbackType() { return mCallbackType; }
    public int getScanResultType() { return SCAN_RESULT_TYPE_FULL; }
    public boolean getLegacy() { return mLegacy; }
    public int getPhy() { return mPhy; }
    public long getReportDelayMillis() { return mReportDelayMillis; }
    /** @hide */
    public int getMatchMode() { return mMatchMode; }
    /** @hide */
    public int getNumOfMatches() { return mNumOfMatches; }

    @Override public int describeContents() { return 0; }
    @Override public void writeToParcel(android.os.Parcel out, int flags) {
        out.writeInt(mScanMode);
        out.writeInt(mCallbackType);
        out.writeLong(mReportDelayMillis);
        out.writeInt(mMatchMode);
        out.writeInt(mNumOfMatches);
        out.writeInt(mLegacy ? 1 : 0);
        out.writeInt(mPhy);
    }
    public static final android.os.Parcelable.Creator<ScanSettings> CREATOR =
            new android.os.Parcelable.Creator<ScanSettings>() {
                @Override public ScanSettings createFromParcel(android.os.Parcel in) {
                    int scanMode = in.readInt();
                    int callbackType = in.readInt();
                    long delay = in.readLong();
                    int matchMode = in.readInt();
                    int matches = in.readInt();
                    boolean legacy = in.readInt() != 0;
                    return new ScanSettings(scanMode, callbackType, delay, matchMode, matches,
                            legacy, in.readInt());
                }
                @Override public ScanSettings[] newArray(int size) {
                    return new ScanSettings[size];
                }
            };

    public static final class Builder {
        private int mScanMode = SCAN_MODE_LOW_POWER;
        private int mCallbackType = CALLBACK_TYPE_ALL_MATCHES;
        private long mReportDelayMillis = 0;
        private int mMatchMode = MATCH_MODE_AGGRESSIVE;
        private int mNumOfMatches = MATCH_NUM_MAX_ADVERTISEMENT;
        private boolean mLegacy = true;
        private int mPhy = PHY_LE_ALL_SUPPORTED;
        public Builder() {}
        public Builder setScanMode(int scanMode) {
            if (scanMode < SCAN_MODE_OPPORTUNISTIC || scanMode > SCAN_MODE_LOW_LATENCY) {
                throw new IllegalArgumentException("invalid scan mode " + scanMode);
            }
            mScanMode = scanMode;
            return this;
        }
        public Builder setCallbackType(int callbackType) {
            final boolean valid = callbackType == CALLBACK_TYPE_ALL_MATCHES
                    || callbackType == CALLBACK_TYPE_FIRST_MATCH
                    || callbackType == CALLBACK_TYPE_MATCH_LOST
                    || callbackType == (CALLBACK_TYPE_FIRST_MATCH | CALLBACK_TYPE_MATCH_LOST);
            if (!valid) throw new IllegalArgumentException("invalid callback type - " + callbackType);
            mCallbackType = callbackType;
            return this;
        }
        public Builder setReportDelay(long reportDelayMillis) {
            if (reportDelayMillis < 0) {
                throw new IllegalArgumentException("reportDelay must be > 0");
            }
            mReportDelayMillis = reportDelayMillis;
            return this;
        }
        public Builder setMatchMode(int matchMode) {
            if (matchMode < MATCH_MODE_AGGRESSIVE || matchMode > MATCH_MODE_STICKY) {
                throw new IllegalArgumentException("invalid matchMode " + matchMode);
            }
            mMatchMode = matchMode;
            return this;
        }
        public Builder setNumOfMatches(int numOfMatches) {
            if (numOfMatches < MATCH_NUM_ONE_ADVERTISEMENT
                    || numOfMatches > MATCH_NUM_MAX_ADVERTISEMENT) {
                throw new IllegalArgumentException("invalid numOfMatches " + numOfMatches);
            }
            mNumOfMatches = numOfMatches;
            return this;
        }
        public Builder setLegacy(boolean legacy) {
            mLegacy = legacy;
            return this;
        }
        public Builder setPhy(int phy) {
            mPhy = phy;
            return this;
        }
        public ScanSettings build() {
            return new ScanSettings(mScanMode, mCallbackType, mReportDelayMillis, mMatchMode,
                    mNumOfMatches, mLegacy, mPhy);
        }
    }
}
