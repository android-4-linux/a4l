// SPDX-License-Identifier: Apache-2.0
// Provenance: android.bluetooth.le public API as the Bluetooth module lists it (AOSP
// packages/modules/Bluetooth/framework/api/current.txt, Apache-2.0) and as the Android SDK
// documents it. Clean-room boot-classpath shim: the real class lives in an apex module that
// a4l does not load. No GPL-3.0 sources. See docs/bluetooth-scope.md.
package android.bluetooth.le;

/** How to advertise: mode, power, whether connectable, and for how long. */
public final class AdvertiseSettings implements android.os.Parcelable {
    public static final int ADVERTISE_MODE_LOW_POWER = 0;
    public static final int ADVERTISE_MODE_BALANCED = 1;
    public static final int ADVERTISE_MODE_LOW_LATENCY = 2;
    public static final int ADVERTISE_TX_POWER_ULTRA_LOW = 0;
    public static final int ADVERTISE_TX_POWER_LOW = 1;
    public static final int ADVERTISE_TX_POWER_MEDIUM = 2;
    public static final int ADVERTISE_TX_POWER_HIGH = 3;
    private static final int LIMITED_ADVERTISING_MAX_MILLIS = 180 * 1000;

    private final int mMode, mTxPowerLevel, mTimeoutMillis;
    private final boolean mConnectable;

    private AdvertiseSettings(int mode, int txPowerLevel, boolean connectable, int timeout) {
        mMode = mode;
        mTxPowerLevel = txPowerLevel;
        mConnectable = connectable;
        mTimeoutMillis = timeout;
    }
    public int getMode() { return mMode; }
    public int getTxPowerLevel() { return mTxPowerLevel; }
    public boolean isConnectable() { return mConnectable; }
    public int getTimeout() { return mTimeoutMillis; }

    @Override public int describeContents() { return 0; }
    @Override public void writeToParcel(android.os.Parcel out, int flags) {
        out.writeInt(mMode);
        out.writeInt(mTxPowerLevel);
        out.writeInt(mConnectable ? 1 : 0);
        out.writeInt(mTimeoutMillis);
    }
    public static final android.os.Parcelable.Creator<AdvertiseSettings> CREATOR =
            new android.os.Parcelable.Creator<AdvertiseSettings>() {
                @Override public AdvertiseSettings createFromParcel(android.os.Parcel in) {
                    int mode = in.readInt();
                    int power = in.readInt();
                    boolean connectable = in.readInt() != 0;
                    return new AdvertiseSettings(mode, power, connectable, in.readInt());
                }
                @Override public AdvertiseSettings[] newArray(int size) {
                    return new AdvertiseSettings[size];
                }
            };

    public static final class Builder {
        private int mMode = ADVERTISE_MODE_LOW_POWER;
        private int mTxPowerLevel = ADVERTISE_TX_POWER_MEDIUM;
        private int mTimeoutMillis = 0;
        private boolean mConnectable = true;
        public Builder() {}
        public Builder setAdvertiseMode(int advertiseMode) {
            if (advertiseMode < ADVERTISE_MODE_LOW_POWER
                    || advertiseMode > ADVERTISE_MODE_LOW_LATENCY) {
                throw new IllegalArgumentException("unknown mode " + advertiseMode);
            }
            mMode = advertiseMode;
            return this;
        }
        public Builder setTxPowerLevel(int txPowerLevel) {
            if (txPowerLevel < ADVERTISE_TX_POWER_ULTRA_LOW
                    || txPowerLevel > ADVERTISE_TX_POWER_HIGH) {
                throw new IllegalArgumentException("unknown tx power level " + txPowerLevel);
            }
            mTxPowerLevel = txPowerLevel;
            return this;
        }
        public Builder setConnectable(boolean connectable) {
            mConnectable = connectable;
            return this;
        }
        public Builder setTimeout(int timeoutMillis) {
            if (timeoutMillis < 0 || timeoutMillis > LIMITED_ADVERTISING_MAX_MILLIS) {
                throw new IllegalArgumentException("timeoutMillis invalid (must be 0-"
                        + LIMITED_ADVERTISING_MAX_MILLIS + " milliseconds)");
            }
            mTimeoutMillis = timeoutMillis;
            return this;
        }
        public AdvertiseSettings build() {
            return new AdvertiseSettings(mMode, mTxPowerLevel, mConnectable, mTimeoutMillis);
        }
    }
}
