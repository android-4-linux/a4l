// SPDX-License-Identifier: Apache-2.0
// Provenance: clean-room android.bluetooth.BluetoothHeadset; public type surface from AOSP android.jar (API 33) stubs
// (Apache-2.0). No GPL-3.0 sources.
package android.bluetooth;

/** The headset profile. BluetoothAdapter.getProfileProxy has none, so none is made. */
public final class BluetoothHeadset implements BluetoothProfile {
    public static final int STATE_AUDIO_DISCONNECTED = 10;
    public static final int STATE_AUDIO_CONNECTING = 11;
    public static final int STATE_AUDIO_CONNECTED = 12;

    private BluetoothHeadset() {}

    @Override public int getConnectionState(BluetoothDevice device) { return STATE_DISCONNECTED; }
    @Override public java.util.List<BluetoothDevice> getConnectedDevices() {
        return java.util.Collections.emptyList();
    }
    @Override public java.util.List<BluetoothDevice> getDevicesMatchingConnectionStates(
            int[] states) {
        return java.util.Collections.emptyList();
    }
    public boolean isNoiseReductionSupported(BluetoothDevice device) { return false; }
    public boolean isVoiceRecognitionSupported(BluetoothDevice device) { return false; }
    public boolean startVoiceRecognition(BluetoothDevice device) { return false; }
    public boolean stopVoiceRecognition(BluetoothDevice device) { return false; }
    public boolean isAudioConnected(BluetoothDevice device) { return false; }
    public boolean sendVendorSpecificResultCode(BluetoothDevice device, String command,
            String arg) {
        return false;
    }
}
