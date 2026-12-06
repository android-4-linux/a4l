// SPDX-License-Identifier: Apache-2.0
// Provenance: android.bluetooth public API as the Bluetooth module lists it (AOSP
// packages/modules/Bluetooth/framework/api/current.txt, Apache-2.0) and as the Android SDK
// documents it. Clean-room boot-classpath shim: the real class lives in an apex module that
// a4l does not load. No GPL-3.0 sources. See docs/bluetooth-scope.md.
package android.bluetooth;

import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.UUID;
import org.acl.internal.BluetoothBridge;

/**
 * A GATT server, as BluetoothManager.openGattServer returns it, over the host's Bluetooth
 * daemon (svc/bluetooth: each service is an application registered with BlueZ's GattManager1,
 * a tree of objects a4l serves on the bus).
 *
 * <p>How it differs from Android, because the daemon owns the links:
 * <ul>
 * <li>The daemon keeps each characteristic's client configuration descriptor (0x2902)
 *     itself. One an app adds is not given to it; when a device turns the characteristic's
 *     notifications on or off, the app is told as a write to that descriptor that wants no
 *     answer, as it would be told on Android.
 * <li>The daemon says a device turned notifications on, not which. That write, and a request
 *     the daemon passes on with no device, are reported for the device that connected last.
 * <li>A notification goes to every device that asked for the characteristic's, not to one.
 * <li>Prepared (queued) writes arrive as the daemon assembled them, as one write.
 * </ul>
 * Callbacks come on a thread kept for GATT callbacks.
 */
public final class BluetoothGattServer implements BluetoothProfile {
    private static final UUID CLIENT_CONFIGURATION =
            UUID.fromString("00002902-0000-1000-8000-00805f9b34fb");
    private static final String NO_DEVICE = "00:00:00:00:00:00";

    private final BluetoothGattServerCallback mCallback;
    private final android.os.Handler mHandler =
            new android.os.Handler(BluetoothGatt.callbackLooper());

    /** One service being served: its attributes by the index the daemon's side uses. */
    private static final class Served {
        BluetoothGattService service;
        final Map<Integer, Object> attributes = new HashMap<>();
        final Map<BluetoothGattCharacteristic, Integer> indexes = new HashMap<>();
        boolean added;
    }

    // All below is guarded by this.
    private final Map<Long, Served> mServed = new java.util.LinkedHashMap<>();
    private final Map<String, Integer> mMtu = new HashMap<>();
    private final List<String> mConnected = new ArrayList<>();
    private boolean mClosed;

    private final BluetoothBridge.ServerListener mListener =
            new BluetoothBridge.ServerListener() {
                @Override public void onAdded(long service, boolean ok) { added(service, ok); }
                @Override public void onRequest(long request, long service, int index,
                        boolean write, String address, int offset, int mtu, byte[] value) {
                    request(request, service, index, write, address, offset, mtu, value);
                }
                @Override public void onSubscribed(long service, int index, boolean enable) {
                    subscribed(service, index, enable);
                }
                @Override public void onLink(String address, boolean connected) {
                    link(address, connected);
                }
            };

    BluetoothGattServer(BluetoothGattServerCallback callback) {
        mCallback = callback;
        BluetoothBridge.addServerListener(mListener);
    }

    private static BluetoothDevice device(String address) {
        return BluetoothAdapter.getDefaultAdapter().getRemoteDevice(address);
    }

    // The device a report is for: the one named, else the one that connected last.
    private BluetoothDevice deviceFor(String address) {
        if (address != null && !address.isEmpty()) return device(address);
        return device(mConnected.isEmpty() ? NO_DEVICE : mConnected.get(mConnected.size() - 1));
    }

    private synchronized void link(final String address, final boolean connected) {
        if (mClosed || connected == mConnected.contains(address)) return;
        if (connected) mConnected.add(address);
        else mConnected.remove(address);
        if (!connected) mMtu.remove(address);
        mHandler.post(new Runnable() {
            @Override public void run() {
                mCallback.onConnectionStateChange(device(address), BluetoothGatt.GATT_SUCCESS,
                        connected ? BluetoothProfile.STATE_CONNECTED
                                : BluetoothProfile.STATE_DISCONNECTED);
            }
        });
    }

    private synchronized void added(long id, final boolean ok) {
        final Served s = mServed.get(id);
        if (mClosed || s == null) return;
        if (ok) s.added = true;
        else mServed.remove(id);
        final BluetoothGattService service = s.service;
        mHandler.post(new Runnable() {
            @Override public void run() {
                mCallback.onServiceAdded(ok ? BluetoothGatt.GATT_SUCCESS
                        : BluetoothGatt.GATT_FAILURE, service);
            }
        });
    }

    private synchronized void request(final long request, long service, int index,
            final boolean write, final String address, final int offset, final int mtu,
            final byte[] value) {
        final Served s = mServed.get(service);
        final Object attribute = s != null ? s.attributes.get(index) : null;
        if (mClosed || attribute == null) {
            if (request != 0) BluetoothBridge.serverRespond(request, BluetoothGatt.GATT_FAILURE, null);
            return;
        }
        final BluetoothDevice device = deviceFor(address);
        final boolean newMtu = mtu > 0 && address != null && !address.isEmpty()
                && !Integer.valueOf(mtu).equals(mMtu.put(address, mtu));
        // Android's request ids are ints; the daemon's side counts in a long that a
        // process does not outrun.
        final int id = (int) request;
        mHandler.post(new Runnable() {
            @Override public void run() {
                if (newMtu) mCallback.onMtuChanged(device, mtu);
                if (attribute instanceof BluetoothGattCharacteristic) {
                    final BluetoothGattCharacteristic c = (BluetoothGattCharacteristic) attribute;
                    if (write) {
                        mCallback.onCharacteristicWriteRequest(device, id, c, false,
                                request != 0, offset, value);
                    } else {
                        mCallback.onCharacteristicReadRequest(device, id, offset, c);
                    }
                } else {
                    final BluetoothGattDescriptor d = (BluetoothGattDescriptor) attribute;
                    if (write) {
                        mCallback.onDescriptorWriteRequest(device, id, d, false, request != 0,
                                offset, value);
                    } else {
                        mCallback.onDescriptorReadRequest(device, id, offset, d);
                    }
                }
            }
        });
    }

    private synchronized void subscribed(long service, int index, final boolean enable) {
        final Served s = mServed.get(service);
        final Object attribute = s != null ? s.attributes.get(index) : null;
        if (mClosed || !(attribute instanceof BluetoothGattCharacteristic)) return;
        final BluetoothGattCharacteristic c = (BluetoothGattCharacteristic) attribute;
        final BluetoothGattDescriptor ccc = c.getDescriptor(CLIENT_CONFIGURATION);
        if (ccc == null) return;  // the app serves no such descriptor to be told through
        final BluetoothDevice device = deviceFor(null);
        final boolean indicate =
                (c.getProperties() & BluetoothGattCharacteristic.PROPERTY_NOTIFY) == 0;
        final byte[] value = !enable ? BluetoothGattDescriptor.DISABLE_NOTIFICATION_VALUE
                : indicate ? BluetoothGattDescriptor.ENABLE_INDICATION_VALUE
                : BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE;
        mHandler.post(new Runnable() {
            @Override public void run() {
                mCallback.onDescriptorWriteRequest(device, 0, ccc, false, false, 0,
                        value.clone());
            }
        });
    }

    public synchronized void close() {
        if (mClosed) return;
        mClosed = true;
        BluetoothBridge.removeServerListener(mListener);
        for (Long id : mServed.keySet()) BluetoothBridge.serverRemove(id);
        mServed.clear();
    }

    public boolean connect(BluetoothDevice device, boolean autoConnect) {
        return device != null && BluetoothBridge.gattConnect(device.getAddress());
    }
    public void cancelConnection(BluetoothDevice device) {
        if (device != null) BluetoothBridge.gattDisconnect(device.getAddress());
    }
    public void setPreferredPhy(BluetoothDevice device, int txPhy, int rxPhy, int phyOptions) {}
    public void readPhy(BluetoothDevice device) {}

    public boolean sendResponse(BluetoothDevice device, int requestId, int status, int offset,
            byte[] value) {
        if (requestId == 0) return false;  // a request that wanted no answer
        BluetoothBridge.serverRespond(requestId, status, value);
        return true;
    }

    @Deprecated public boolean notifyCharacteristicChanged(BluetoothDevice device,
            BluetoothGattCharacteristic characteristic, boolean confirm) {
        final byte[] value = characteristic != null ? characteristic.getValue() : null;
        return value != null && notifyCharacteristicChanged(device, characteristic, confirm,
                value) == BluetoothStatusCodes.SUCCESS;
    }

    public synchronized int notifyCharacteristicChanged(final BluetoothDevice device,
            BluetoothGattCharacteristic characteristic, boolean confirm, byte[] value) {
        if (device == null || characteristic == null || value == null) {
            throw new IllegalArgumentException("null argument");
        }
        for (Map.Entry<Long, Served> e : mServed.entrySet()) {
            final Integer index = e.getValue().indexes.get(characteristic);
            if (index == null || !e.getValue().added) continue;
            final boolean sent = BluetoothBridge.serverNotify(e.getKey(), index, value.clone());
            mHandler.post(new Runnable() {
                @Override public void run() {
                    mCallback.onNotificationSent(device, sent ? BluetoothGatt.GATT_SUCCESS
                            : BluetoothGatt.GATT_FAILURE);
                }
            });
            return sent ? BluetoothStatusCodes.SUCCESS : BluetoothStatusCodes.ERROR_UNKNOWN;
        }
        return BluetoothStatusCodes.ERROR_PROFILE_SERVICE_NOT_BOUND;
    }

    // Serve a service. Its client configuration descriptors stay with a4l (see above); the
    // outcome arrives as onServiceAdded.
    public synchronized boolean addService(BluetoothGattService service) {
        if (mClosed || service == null) return false;
        final Served s = new Served();
        s.service = service;
        final List<Boolean> descriptor = new ArrayList<>();
        final List<Integer> index = new ArrayList<>(), parent = new ArrayList<>();
        final List<Integer> properties = new ArrayList<>(), permissions = new ArrayList<>();
        final List<String> uuids = new ArrayList<>();
        int next = 0;
        for (BluetoothGattCharacteristic c : service.getCharacteristics()) {
            final int ci = next++;
            s.attributes.put(ci, c);
            s.indexes.put(c, ci);
            descriptor.add(false);
            index.add(ci);
            parent.add(-1);
            uuids.add(c.getUuid().toString());
            properties.add(c.getProperties());
            permissions.add(c.getPermissions());
            for (BluetoothGattDescriptor d : c.getDescriptors()) {
                if (CLIENT_CONFIGURATION.equals(d.getUuid())) continue;
                final int di = next++;
                s.attributes.put(di, d);
                descriptor.add(true);
                index.add(di);
                parent.add(ci);
                uuids.add(d.getUuid().toString());
                properties.add(0);
                permissions.add(d.getPermissions());
            }
        }
        final int n = index.size();
        final boolean[] isDescriptor = new boolean[n];
        final int[] indexes = new int[n], parents = new int[n], props = new int[n];
        final int[] perms = new int[n];
        for (int i = 0; i < n; i++) {
            isDescriptor[i] = descriptor.get(i);
            indexes[i] = index.get(i);
            parents[i] = parent.get(i);
            props[i] = properties.get(i);
            perms[i] = permissions.get(i);
        }
        final long id = BluetoothBridge.newServiceId();
        mServed.put(id, s);
        if (!BluetoothBridge.serverAdd(id, service.getUuid().toString(),
                service.getType() == BluetoothGattService.SERVICE_TYPE_PRIMARY, isDescriptor,
                indexes, parents, uuids.toArray(new String[0]), props, perms)) {
            mServed.remove(id);
            return false;
        }
        return true;
    }

    public synchronized boolean removeService(BluetoothGattService service) {
        for (Map.Entry<Long, Served> e : mServed.entrySet()) {
            if (e.getValue().service != service) continue;
            BluetoothBridge.serverRemove(e.getKey());
            mServed.remove(e.getKey());
            return true;
        }
        return false;
    }

    public synchronized void clearServices() {
        for (Long id : mServed.keySet()) BluetoothBridge.serverRemove(id);
        mServed.clear();
    }

    public synchronized List<BluetoothGattService> getServices() {
        final List<BluetoothGattService> out = new ArrayList<>();
        for (Served s : mServed.values()) if (s.added) out.add(s.service);
        return out;
    }
    public synchronized BluetoothGattService getService(UUID uuid) {
        for (Served s : mServed.values()) {
            if (s.added && s.service.getUuid().equals(uuid)) return s.service;
        }
        return null;
    }

    @Override public int getConnectionState(BluetoothDevice device) {
        throw new UnsupportedOperationException("Use BluetoothManager#getConnectionState instead.");
    }
    @Override public List<BluetoothDevice> getConnectedDevices() {
        throw new UnsupportedOperationException("Use BluetoothManager#getConnectedDevices instead.");
    }
    @Override public List<BluetoothDevice> getDevicesMatchingConnectionStates(int[] states) {
        throw new UnsupportedOperationException(
                "Use BluetoothManager#getDevicesMatchingConnectionStates instead.");
    }
}
