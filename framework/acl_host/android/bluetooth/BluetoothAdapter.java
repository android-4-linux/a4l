// SPDX-License-Identifier: Apache-2.0
// Provenance: android.bluetooth.BluetoothAdapter public surface (AOSP android.jar api-33
// stubs, Apache-2.0); backed by the a4l svc/bluetooth host BlueZ backend via
// org.acl.internal.BluetoothBridge. Clean-room shim on the boot classpath (the real class
// lives in an apex module, absent from $BOOT). No GPL-3.0 sources. See docs/bluetooth-scope.md.
package android.bluetooth;

import java.util.LinkedHashSet;
import java.util.Set;

/**
 * A minimal BluetoothAdapter that maps to the host BlueZ adapter (org.bluez.Adapter1) through
 * {@link org.acl.internal.BluetoothBridge}. P1 (read + basic mutation): state/address/name,
 * bonded devices, discovery. LE / advertising / RFCOMM sockets and the profile proxies are
 * follow-on phases (getProfileProxy returns false for now).
 */
public final class BluetoothAdapter {
    public static final int STATE_OFF = 10;
    public static final int STATE_TURNING_ON = 11;
    public static final int STATE_ON = 12;
    public static final int STATE_TURNING_OFF = 13;

    public static final int STATE_DISCONNECTED = 0;
    public static final int STATE_CONNECTING = 1;
    public static final int STATE_CONNECTED = 2;
    public static final int STATE_DISCONNECTING = 3;

    public static final int SCAN_MODE_NONE = 20;
    public static final int SCAN_MODE_CONNECTABLE = 21;
    public static final int SCAN_MODE_CONNECTABLE_DISCOVERABLE = 23;

    public static final int ERROR = Integer.MIN_VALUE;

    public static final String ACTION_STATE_CHANGED = "android.bluetooth.adapter.action.STATE_CHANGED";
    public static final String ACTION_DISCOVERY_STARTED = "android.bluetooth.adapter.action.DISCOVERY_STARTED";
    public static final String ACTION_DISCOVERY_FINISHED = "android.bluetooth.adapter.action.DISCOVERY_FINISHED";
    public static final String ACTION_SCAN_MODE_CHANGED = "android.bluetooth.adapter.action.SCAN_MODE_CHANGED";
    public static final String ACTION_LOCAL_NAME_CHANGED = "android.bluetooth.adapter.action.LOCAL_NAME_CHANGED";
    public static final String ACTION_REQUEST_ENABLE = "android.bluetooth.adapter.action.REQUEST_ENABLE";
    public static final String ACTION_REQUEST_DISCOVERABLE = "android.bluetooth.adapter.action.REQUEST_DISCOVERABLE";
    public static final String EXTRA_STATE = "android.bluetooth.adapter.extra.STATE";
    public static final String EXTRA_PREVIOUS_STATE = "android.bluetooth.adapter.extra.PREVIOUS_STATE";
    public static final String EXTRA_SCAN_MODE = "android.bluetooth.adapter.extra.SCAN_MODE";
    public static final String EXTRA_LOCAL_NAME = "android.bluetooth.adapter.extra.LOCAL_NAME";

    private static BluetoothAdapter sAdapter;

    /** The default adapter (deprecated static entry apps still use); null only with no host bus. */
    public static synchronized BluetoothAdapter getDefaultAdapter() {
        if (sAdapter == null) sAdapter = new BluetoothAdapter();
        return sAdapter;
    }

    BluetoothAdapter() {}

    public int getState() { return org.acl.internal.BluetoothBridge.adapterState(); }
    public int getLeState() { return getState(); }
    public boolean isEnabled() { return getState() == STATE_ON; }
    public boolean enable() {
        org.acl.internal.BluetoothBridge.need("android.permission.BLUETOOTH_CONNECT");
        return org.acl.internal.BluetoothBridge.setPowered(true);
    }
    public boolean disable() {
        org.acl.internal.BluetoothBridge.need("android.permission.BLUETOOTH_CONNECT");
        return org.acl.internal.BluetoothBridge.setPowered(false);
    }

    // Since Android 6 an app is not told the adapter's address: it identifies the machine.
    public String getAddress() {
        org.acl.internal.BluetoothBridge.need("android.permission.BLUETOOTH_CONNECT");
        return "02:00:00:00:00:00";
    }
    public String getName() {
        org.acl.internal.BluetoothBridge.need("android.permission.BLUETOOTH_CONNECT");
        return org.acl.internal.BluetoothBridge.name();
    }
    public boolean setName(String name) { return false; }

    public int getScanMode() {
        org.acl.internal.BluetoothBridge.need("android.permission.BLUETOOTH_SCAN");
        return SCAN_MODE_NONE;
    }
    public boolean isDiscovering() {
        org.acl.internal.BluetoothBridge.need("android.permission.BLUETOOTH_SCAN");
        return org.acl.internal.BluetoothBridge.isDiscovering();
    }
    public boolean startDiscovery() {
        org.acl.internal.BluetoothBridge.need("android.permission.BLUETOOTH_SCAN");
        return org.acl.internal.BluetoothBridge.startDiscovery();
    }
    public boolean cancelDiscovery() {
        org.acl.internal.BluetoothBridge.need("android.permission.BLUETOOTH_SCAN");
        return org.acl.internal.BluetoothBridge.stopDiscovery();
    }

    public Set<BluetoothDevice> getBondedDevices() {
        org.acl.internal.BluetoothBridge.need("android.permission.BLUETOOTH_CONNECT");
        LinkedHashSet<BluetoothDevice> set = new LinkedHashSet<>();
        for (String addr : org.acl.internal.BluetoothBridge.bondedAddresses()) {
            set.add(new BluetoothDevice(addr));
        }
        return set;
    }

    public BluetoothDevice getRemoteDevice(String address) { return new BluetoothDevice(address); }
    public BluetoothDevice getRemoteDevice(byte[] address) {
        if (address == null || address.length != 6) {
            throw new IllegalArgumentException("Bluetooth address must have 6 bytes");
        }
        StringBuilder sb = new StringBuilder(17);
        for (int i = 0; i < 6; i++) {
            if (i != 0) sb.append(':');
            sb.append(String.format("%02X", address[i] & 0xff));
        }
        return new BluetoothDevice(sb.toString());
    }

    public int getProfileConnectionState(int profile) { return STATE_DISCONNECTED; }

    // Hand out the profile proxy backed by svc/bluetooth → BlueZ. A2DP is implemented; other
    // profiles report unavailable. The ServiceListener is notified on the main thread.
    public boolean getProfileProxy(android.content.Context context,
                                   final BluetoothProfile.ServiceListener listener, final int profile) {
        final BluetoothProfile proxy;
        if (profile == BluetoothProfile.A2DP) {
            proxy = new BluetoothA2dp();
        } else {
            return false;
        }
        android.util.Log.i("acl.bt", "getProfileProxy A2DP -> BluetoothA2dp (BlueZ-backed)");
        if (listener != null) {
            new android.os.Handler(android.os.Looper.getMainLooper()).post(new Runnable() {
                @Override public void run() { listener.onServiceConnected(profile, proxy); }
            });
        }
        return true;
    }
    public void closeProfileProxy(int profile, BluetoothProfile proxy) {}

    // Advertising is the daemon's to offer; where it cannot, starting says so.
    public boolean isMultipleAdvertisementSupported() { return getState() == STATE_ON; }
    public boolean isOffloadedFilteringSupported() { return false; }
    public boolean isOffloadedScanBatchingSupported() { return false; }

    // LE for scans while Bluetooth is off, which the host's daemon does not have: LE is on
    // when Bluetooth is, and an app cannot turn it on or off by itself.
    public boolean isBleScanAlwaysAvailable() { return false; }
    public boolean isLeEnabled() { return getState() == STATE_ON; }
    public boolean enableBLE() { return false; }
    public boolean disableBLE() { return false; }

    // The LE scanner, over the host's Bluetooth daemon (see BluetoothLeScanner). Null while
    // Bluetooth is off, as on Android.
    public android.bluetooth.le.BluetoothLeScanner getBluetoothLeScanner() {
        if (getState() != STATE_ON) return null;
        return new android.bluetooth.le.BluetoothLeScanner();
    }

    // The advertiser, over the host's Bluetooth daemon (see BluetoothLeAdvertiser). Null while
    // Bluetooth is off, as on Android.
    public android.bluetooth.le.BluetoothLeAdvertiser getBluetoothLeAdvertiser() {
        if (getState() != STATE_ON) return null;
        return new android.bluetooth.le.BluetoothLeAdvertiser();
    }
    public boolean isLe2MPhySupported() { return false; }
    /** No LE Audio. These answer a BluetoothStatusCodes value (API 33), not a boolean. */
    public int isLeAudioSupported() { return BluetoothStatusCodes.FEATURE_NOT_SUPPORTED; }
    public int isLeAudioBroadcastSourceSupported() {
        return BluetoothStatusCodes.FEATURE_NOT_SUPPORTED;
    }
    public int isLeAudioBroadcastAssistantSupported() {
        return BluetoothStatusCodes.FEATURE_NOT_SUPPORTED;
    }
    public boolean isLeCodedPhySupported() { return false; }
    public boolean isLeExtendedAdvertisingSupported() { return false; }
    public boolean isLePeriodicAdvertisingSupported() { return false; }
    public int getLeMaximumAdvertisingDataLength() { return 31; }

    /** The scan callback of the API before BluetoothLeScanner. */
    public interface LeScanCallback {
        void onLeScan(BluetoothDevice device, int rssi, byte[] scanRecord);
    }
    private static final java.util.Map<LeScanCallback, org.acl.internal.BluetoothBridge.ScanListener>
            sLeScans = new java.util.HashMap<>();

    @Deprecated public boolean startLeScan(LeScanCallback callback) {
        return startLeScan(null, callback);
    }
    // The same scan BluetoothLeScanner runs, reported the old way: the device, its signal
    // strength and its advertising data, on the main thread.
    @Deprecated public boolean startLeScan(final java.util.UUID[] serviceUuids,
            final LeScanCallback callback) {
        if (callback == null || getState() != STATE_ON) return false;
        final android.os.Handler main =
                new android.os.Handler(android.os.Looper.getMainLooper());
        final org.acl.internal.BluetoothBridge.ScanListener listener =
                new org.acl.internal.BluetoothBridge.ScanListener() {
                    @Override public void onAdvert(final android.bluetooth.le.ScanResult r) {
                        final android.bluetooth.le.ScanRecord record = r.getScanRecord();
                        if (serviceUuids != null && serviceUuids.length > 0) {
                            final java.util.List<android.os.ParcelUuid> has =
                                    record != null ? record.getServiceUuids() : null;
                            if (has == null) return;
                            for (java.util.UUID u : serviceUuids) {
                                if (!has.contains(new android.os.ParcelUuid(u))) return;
                            }
                        }
                        main.post(new Runnable() {
                            @Override public void run() {
                                callback.onLeScan(r.getDevice(), r.getRssi(),
                                        record != null ? record.getBytes() : new byte[0]);
                            }
                        });
                    }
                };
        synchronized (sLeScans) {
            if (sLeScans.containsKey(callback)) return false;
            if (!org.acl.internal.BluetoothBridge.addScanListener(listener)) return false;
            sLeScans.put(callback, listener);
        }
        return true;
    }
    @Deprecated public void stopLeScan(LeScanCallback callback) {
        final org.acl.internal.BluetoothBridge.ScanListener listener;
        synchronized (sLeScans) {
            listener = sLeScans.remove(callback);
        }
        if (listener != null) org.acl.internal.BluetoothBridge.removeScanListener(listener);
    }

    /** Validate an "AA:BB:CC:DD:EE:FF" address, mirroring BluetoothAdapter.checkBluetoothAddress. */
    public static boolean checkBluetoothAddress(String address) {
        if (address == null || address.length() != 17) return false;
        for (int i = 0; i < 17; i++) {
            char c = address.charAt(i);
            if ((i % 3) == 2) {
                if (c != ':') return false;
            } else if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f'))) {
                return false;
            }
        }
        return true;
    }

    public BluetoothDevice getRemoteLeDevice(String address, int addressType) {
        return getRemoteDevice(address);
    }
    public java.time.Duration getDiscoverableTimeout() { return null; }
    public int getMaxConnectedAudioDevices() { return 1; }

    // a4l has no Bluetooth sockets. An app is told as when the adapter cannot listen.
    private static BluetoothServerSocket listen() throws java.io.IOException {
        org.acl.internal.BluetoothBridge.need("android.permission.BLUETOOTH_CONNECT");
        throw new java.io.IOException("a4l has no Bluetooth sockets");
    }
    public BluetoothServerSocket listenUsingRfcommWithServiceRecord(String name,
            java.util.UUID uuid) throws java.io.IOException {
        return listen();
    }
    public BluetoothServerSocket listenUsingInsecureRfcommWithServiceRecord(String name,
            java.util.UUID uuid) throws java.io.IOException {
        return listen();
    }
    public BluetoothServerSocket listenUsingL2capChannel() throws java.io.IOException {
        return listen();
    }
    public BluetoothServerSocket listenUsingInsecureL2capChannel() throws java.io.IOException {
        return listen();
    }
}
