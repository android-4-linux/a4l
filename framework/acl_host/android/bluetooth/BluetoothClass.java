// SPDX-License-Identifier: Apache-2.0
// Provenance: android.bluetooth.BluetoothClass public surface (AOSP android.jar api-33
// stubs, Apache-2.0); the class-of-device bitfield from BlueZ Device1.Class. Clean-room
// boot-classpath shim. No GPL-3.0 sources.
package android.bluetooth;

/** The class-of-device bitfield (BlueZ Device1 "Class"), decoded per the Bluetooth CoD spec. */
public final class BluetoothClass implements android.os.Parcelable {
    private final int mClass;

    public BluetoothClass(int deviceClass) { mClass = deviceClass; }

    public int getMajorDeviceClass() { return mClass & 0x1f00; }
    public int getDeviceClass() { return mClass & 0x1ffc; }
    public boolean hasService(int service) { return (mClass & service) != 0; }

    @Override public boolean equals(Object o) {
        return (o instanceof BluetoothClass) && mClass == ((BluetoothClass) o).mClass;
    }
    @Override public int hashCode() { return mClass; }
    @Override public String toString() { return Integer.toHexString(mClass); }

    public static final int PROFILE_HEADSET = 0;
    public static final int PROFILE_A2DP = 1;
    public static final int PROFILE_HID = 3;

    /** Whether a device of this class has the profile, by what the class says. */
    public boolean doesClassMatch(int profile) {
        final int major = getMajorDeviceClass();
        final int device = getDeviceClass();
        switch (profile) {
            case PROFILE_A2DP:
                return hasService(0x40000) || device == 0x0414 || device == 0x0418
                        || device == 0x0420 || device == 0x0428;
            case PROFILE_HEADSET:
                return hasService(0x40000) || device == 0x0404 || device == 0x0408
                        || device == 0x0420;
            case PROFILE_HID:
                return major == 0x0500;
            default:
                return false;
        }
    }

    @Override public int describeContents() { return 0; }
    @Override public void writeToParcel(android.os.Parcel out, int flags) {
        out.writeInt(mClass);
    }
    public static final android.os.Parcelable.Creator<BluetoothClass> CREATOR =
            new android.os.Parcelable.Creator<BluetoothClass>() {
        @Override public BluetoothClass createFromParcel(android.os.Parcel in) {
            return new BluetoothClass(in.readInt());
        }
        @Override public BluetoothClass[] newArray(int n) { return new BluetoothClass[n]; }
    };
}
