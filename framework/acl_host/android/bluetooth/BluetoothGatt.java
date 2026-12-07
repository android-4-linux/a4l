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
 * A GATT client's link to a remote device, as BluetoothDevice.connectGatt returns it, over the
 * host's Bluetooth daemon (svc/bluetooth: BlueZ's Device1 and its GattService1,
 * GattCharacteristic1 and GattDescriptor1 objects).
 *
 * <p>How it differs from Android, because the daemon owns the link:
 * <ul>
 * <li>The daemon discovers the services itself when the link comes up; discoverServices
 *     reports them once it has.
 * <li>The daemon does not show a characteristic's client configuration descriptor (0x2902): it
 *     writes it itself when notifications are turned on. One is put in each characteristic
 *     that notifies or indicates, and a write to it turns notifications on or off, so an app
 *     that enables notifications the Android way gets them.
 * <li>The MTU and the PHY are the daemon's: requestMtu reports the MTU it negotiated, and
 *     the PHY calls answer that they are not supported. Connection priority is accepted and
 *     not applied.
 * <li>A reliable-write transaction is kept here and sent when it is executed, one reliable
 *     write to a characteristic (see beginReliableWrite).
 * </ul>
 * Callbacks come on the Handler connectGatt was given, or on one thread kept for them.
 */
public final class BluetoothGatt implements BluetoothProfile {
    public static final int GATT_SUCCESS = 0;
    public static final int GATT_READ_NOT_PERMITTED = 0x2;
    public static final int GATT_WRITE_NOT_PERMITTED = 0x3;
    public static final int GATT_INSUFFICIENT_AUTHENTICATION = 0x5;
    public static final int GATT_REQUEST_NOT_SUPPORTED = 0x6;
    public static final int GATT_INVALID_OFFSET = 0x7;
    public static final int GATT_INSUFFICIENT_AUTHORIZATION = 0x8;
    public static final int GATT_INVALID_ATTRIBUTE_LENGTH = 0xd;
    public static final int GATT_INSUFFICIENT_ENCRYPTION = 0xf;
    public static final int GATT_CONNECTION_CONGESTED = 0x8f;
    public static final int GATT_FAILURE = 0x101;
    public static final int CONNECTION_PRIORITY_BALANCED = 0;
    public static final int CONNECTION_PRIORITY_HIGH = 1;
    public static final int CONNECTION_PRIORITY_LOW_POWER = 2;

    private static final UUID CLIENT_CONFIGURATION =
            UUID.fromString("00002902-0000-1000-8000-00805f9b34fb");
    private static final int DEFAULT_MTU = 23;
    private static android.os.HandlerThread sThread;

    static synchronized android.os.Looper callbackLooper() {
        if (sThread == null) {
            sThread = new android.os.HandlerThread("a4l-gatt");
            sThread.start();
        }
        return sThread.getLooper();
    }

    private final BluetoothDevice mDevice;
    private final BluetoothGattCallback mCallback;
    private final android.os.Handler mHandler;

    // All below is guarded by this.
    private int mState = BluetoothProfile.STATE_DISCONNECTED;
    private boolean mResolved, mDiscoverPending, mBusy, mClosed, mListening;
    private List<BluetoothGattService> mServices = new ArrayList<>();
    private final Map<BluetoothGattCharacteristic, String> mCharacteristicPaths = new HashMap<>();
    private final Map<String, BluetoothGattCharacteristic> mCharacteristics = new HashMap<>();
    private final Map<BluetoothGattDescriptor, String> mDescriptorPaths = new HashMap<>();
    // Characteristics the app asked to hear of (setCharacteristicNotification), and those the
    // daemon is notifying for (a write to the client configuration descriptor).
    private final java.util.Set<BluetoothGattCharacteristic> mWanted = new java.util.HashSet<>();
    private final Map<BluetoothGattCharacteristic, byte[]> mConfigured = new HashMap<>();
    // The writes of a reliable-write transaction under way (characteristic, path, value), or
    // null when none is.
    private List<Object[]> mReliable;
    // disconnect() was called on the link that is up: its going is then no error.
    private boolean mAskedDisconnect;
    // The status Android gives a link that went for a reason the stack does not name.
    private static final int GATT_ERROR = 0x85;
    // The calls this client has refused, each with its reason (see refused).
    private final java.util.Set<String> mRefusals = new java.util.HashSet<>();

    private final BluetoothBridge.GattListener mListener = new BluetoothBridge.GattListener() {
        @Override public void onLink(boolean connected, boolean resolved, int reason) {
            linkChanged(connected, resolved, reason);
        }
        @Override public void onConnectFailed() { connectFailed(); }
        @Override public void onChanged(String path, byte[] value) { changed(path, value); }
    };

    BluetoothGatt(BluetoothDevice device, BluetoothGattCallback callback,
            android.os.Handler handler) {
        mDevice = device;
        mCallback = callback;
        mHandler = handler != null ? handler : new android.os.Handler(callbackLooper());
    }

    private void post(Runnable r) { mHandler.post(r); }

    // A call refused here, before anything reached the device, is warned of the first time
    // for each reason: an app's own error for it rarely says that a4l refused it, and a
    // Bluetooth trace does not show it. Always returns false, for the caller to return.
    private synchronized boolean refused(String call, String why) {
        if (mRefusals.add(call + ": " + why)) {
            android.util.Log.w("acl.gatt", call + " refused: " + why);
        }
        return false;
    }

    private void reportState(final int status, final int newState) {
        post(new Runnable() {
            @Override public void run() {
                mCallback.onConnectionStateChange(BluetoothGatt.this, status, newState);
            }
        });
    }

    private synchronized void linkChanged(boolean connected, boolean resolved, int reason) {
        if (mClosed) return;
        if (connected && mState != BluetoothProfile.STATE_CONNECTED) {
            mAskedDisconnect = false;
            mState = BluetoothProfile.STATE_CONNECTED;
            reportState(GATT_SUCCESS, BluetoothProfile.STATE_CONNECTED);
        } else if (!connected && mState == BluetoothProfile.STATE_CONNECTED) {
            mState = BluetoothProfile.STATE_DISCONNECTED;
            mBusy = false;
            mReliable = null;
            mDiscoverPending = false;
            mConfigured.clear();
            // As Android: success for a link the app closed, and for one that went by
            // itself why it went, which an app reads to decide whether to connect again.
            // GATT_ERROR where the daemon does not say.
            final int status = mAskedDisconnect ? GATT_SUCCESS
                    : reason != 0 ? reason : GATT_ERROR;
            mAskedDisconnect = false;
            reportState(status, BluetoothProfile.STATE_DISCONNECTED);
        }
        mResolved = connected && resolved;
        if (mResolved && mDiscoverPending) {
            mDiscoverPending = false;
            reportServices();
        }
    }

    private synchronized void connectFailed() {
        if (mClosed || mState != BluetoothProfile.STATE_CONNECTING) return;
        mState = BluetoothProfile.STATE_DISCONNECTED;
        reportState(GATT_FAILURE, BluetoothProfile.STATE_DISCONNECTED);
    }

    private void changed(String path, final byte[] value) {
        final BluetoothGattCharacteristic c;
        synchronized (this) {
            c = mCharacteristics.get(path);
            if (mClosed || c == null || !mWanted.contains(c)) return;
        }
        post(new Runnable() {
            @Override public void run() {
                mCallback.onCharacteristicChanged(BluetoothGatt.this, c, value);
            }
        });
    }

    public synchronized boolean connect() {
        if (mClosed) return refused("connect", "client closed");
        if (mState != BluetoothProfile.STATE_DISCONNECTED) {
            return refused("connect", "already connected or connecting");
        }
        if (!mListening) {
            BluetoothBridge.addGattListener(mDevice.getAddress(), mListener);
            mListening = true;
        }
        mState = BluetoothProfile.STATE_CONNECTING;
        // A device the daemon does not know (never scanned, or no daemon) cannot be reached.
        if (!BluetoothBridge.gattConnect(mDevice.getAddress())) connectFailed();
        return true;
    }

    public synchronized void disconnect() {
        if (mClosed || mState == BluetoothProfile.STATE_DISCONNECTED) return;
        mAskedDisconnect = true;
        BluetoothBridge.gattDisconnect(mDevice.getAddress());
    }

    // The link is the daemon's and other clients may use it; it is dropped with this
    // device's last client.
    public synchronized void close() {
        if (mClosed) return;
        mClosed = true;
        final boolean last = !mListening
                || BluetoothBridge.removeGattListener(mDevice.getAddress(), mListener);
        mListening = false;
        if (last && mState != BluetoothProfile.STATE_DISCONNECTED) {
            BluetoothBridge.gattDisconnect(mDevice.getAddress());
        }
        mState = BluetoothProfile.STATE_DISCONNECTED;
    }

    public BluetoothDevice getDevice() { return mDevice; }

    public synchronized boolean discoverServices() {
        if (mClosed || mState != BluetoothProfile.STATE_CONNECTED) {
            return refused("discoverServices", "not connected");
        }
        if (mResolved) reportServices();
        else mDiscoverPending = true;
        return true;
    }

    // Build the services from the daemon's objects and tell the callback. Holds this.
    private void reportServices() {
        final Map<String, BluetoothGattService> services = new HashMap<>();
        final List<BluetoothGattService> ordered = new ArrayList<>();
        mCharacteristicPaths.clear();
        mCharacteristics.clear();
        mDescriptorPaths.clear();
        int instance = 1;
        for (String line : BluetoothBridge.gattAttributes(mDevice.getAddress())) {
            final String[] f = line.split("\t", -1);
            if (f.length != 6) continue;
            final UUID uuid;
            try {
                uuid = UUID.fromString(f[3]);
            } catch (IllegalArgumentException e) {
                continue;
            }
            final String path = f[1], parent = f[2];
            if (f[0].equals("0")) {
                final BluetoothGattService s = new BluetoothGattService(uuid, instance++,
                        f[4].equals("1") ? BluetoothGattService.SERVICE_TYPE_PRIMARY
                                : BluetoothGattService.SERVICE_TYPE_SECONDARY);
                services.put(path, s);
                ordered.add(s);
            } else if (f[0].equals("1")) {
                final BluetoothGattService s = services.get(parent);
                if (s == null) continue;
                int properties = 0;
                try { properties = Integer.parseInt(f[5]); } catch (NumberFormatException e) {}
                final BluetoothGattCharacteristic c =
                        new BluetoothGattCharacteristic(uuid, instance++, properties, 0);
                s.addCharacteristic(c);
                mCharacteristicPaths.put(c, path);
                mCharacteristics.put(path, c);
            } else {
                final BluetoothGattCharacteristic c = mCharacteristics.get(parent);
                if (c == null) continue;
                final BluetoothGattDescriptor d = new BluetoothGattDescriptor(uuid, instance++, 0);
                c.addDescriptor(d);
                mDescriptorPaths.put(d, path);
            }
        }
        final int notifies = BluetoothGattCharacteristic.PROPERTY_NOTIFY
                | BluetoothGattCharacteristic.PROPERTY_INDICATE;
        for (BluetoothGattCharacteristic c : mCharacteristics.values()) {
            if ((c.getProperties() & notifies) != 0
                    && c.getDescriptor(CLIENT_CONFIGURATION) == null) {
                c.addDescriptor(new BluetoothGattDescriptor(CLIENT_CONFIGURATION, instance++,
                        BluetoothGattDescriptor.PERMISSION_READ
                                | BluetoothGattDescriptor.PERMISSION_WRITE));
            }
        }
        mServices = ordered;
        post(new Runnable() {
            @Override public void run() {
                mCallback.onServicesDiscovered(BluetoothGatt.this, GATT_SUCCESS);
            }
        });
    }

    public synchronized List<BluetoothGattService> getServices() {
        return new ArrayList<>(mServices);
    }
    public synchronized BluetoothGattService getService(UUID uuid) {
        for (BluetoothGattService s : mServices) {
            if (s.getUuid().equals(uuid)) return s;
        }
        return null;
    }

    private synchronized void operationDone() { mBusy = false; }

    // One operation at a time, as on Android: a second one before the first has answered is
    // refused.
    public synchronized boolean readCharacteristic(final BluetoothGattCharacteristic c) {
        final String path = mCharacteristicPaths.get(c);
        if (mState != BluetoothProfile.STATE_CONNECTED) {
            return refused("readCharacteristic", "not connected");
        }
        if (path == null) return refused("readCharacteristic", "not a characteristic of this link");
        if (mBusy) return refused("readCharacteristic", "another operation is under way");
        if ((c.getProperties() & BluetoothGattCharacteristic.PROPERTY_READ) == 0) {
            return refused("readCharacteristic", "the characteristic is not readable");
        }
        mBusy = BluetoothBridge.gattRead(path, false, new BluetoothBridge.GattReply() {
            @Override public void done(final int status, final byte[] value) {
                operationDone();
                post(new Runnable() {
                    @Override public void run() {
                        mCallback.onCharacteristicRead(BluetoothGatt.this, c, value, status);
                    }
                });
            }
        });
        return mBusy || refused("readCharacteristic", "the daemon did not take it");
    }

    @Deprecated public boolean writeCharacteristic(BluetoothGattCharacteristic c) {
        final byte[] value = c != null ? c.getValue() : null;
        return value != null && writeCharacteristic(c, value, c.getWriteType())
                == BluetoothStatusCodes.SUCCESS;
    }

    public synchronized int writeCharacteristic(final BluetoothGattCharacteristic c,
            byte[] value, int writeType) {
        if (c == null || value == null) throw new IllegalArgumentException("null argument");
        final String path = mCharacteristicPaths.get(c);
        final int writable = BluetoothGattCharacteristic.PROPERTY_WRITE
                | BluetoothGattCharacteristic.PROPERTY_WRITE_NO_RESPONSE;
        if (path == null || mState != BluetoothProfile.STATE_CONNECTED) {
            refused("writeCharacteristic", path == null ? "not a characteristic of this link"
                    : "not connected");
            return BluetoothStatusCodes.ERROR_PROFILE_SERVICE_NOT_BOUND;
        }
        if ((c.getProperties() & writable) == 0) {
            refused("writeCharacteristic", "the characteristic is not writable");
            return BluetoothStatusCodes.ERROR_GATT_WRITE_NOT_ALLOWED;
        }
        if (mBusy) {
            refused("writeCharacteristic", "another operation is under way");
            return BluetoothStatusCodes.ERROR_GATT_WRITE_REQUEST_BUSY;
        }
        if (mReliable != null) {
            // Held until executeReliableWrite; the device has not seen it, and Android would
            // by now have had it echo the value back.
            mReliable.add(new Object[] {c, path, value.clone()});
            post(new Runnable() {
                @Override public void run() {
                    mCallback.onCharacteristicWrite(BluetoothGatt.this, c, GATT_SUCCESS);
                }
            });
            return BluetoothStatusCodes.SUCCESS;
        }
        mBusy = BluetoothBridge.gattWrite(path, false, value.clone(),
                writeType == BluetoothGattCharacteristic.WRITE_TYPE_NO_RESPONSE
                        ? BluetoothBridge.WRITE_COMMAND : BluetoothBridge.WRITE_REQUEST,
                new BluetoothBridge.GattReply() {
                    @Override public void done(final int status, byte[] unused) {
                        operationDone();
                        post(new Runnable() {
                            @Override public void run() {
                                mCallback.onCharacteristicWrite(BluetoothGatt.this, c, status);
                            }
                        });
                    }
                });
        if (mBusy) return BluetoothStatusCodes.SUCCESS;
        refused("writeCharacteristic", "the daemon did not take it");
        return BluetoothStatusCodes.ERROR_UNKNOWN;
    }

    public synchronized boolean readDescriptor(final BluetoothGattDescriptor d) {
        if (d == null) return refused("readDescriptor", "no descriptor given");
        if (mState != BluetoothProfile.STATE_CONNECTED) {
            return refused("readDescriptor", "not connected");
        }
        if (mBusy) return refused("readDescriptor", "another operation is under way");
        final BluetoothGattCharacteristic c = d.getCharacteristic();
        if (CLIENT_CONFIGURATION.equals(d.getUuid()) && mCharacteristicPaths.containsKey(c)) {
            final byte[] set = mConfigured.get(c);
            final byte[] value = set != null ? set.clone()
                    : BluetoothGattDescriptor.DISABLE_NOTIFICATION_VALUE.clone();
            post(new Runnable() {
                @Override public void run() {
                    mCallback.onDescriptorRead(BluetoothGatt.this, d, GATT_SUCCESS, value);
                }
            });
            return true;
        }
        final String path = mDescriptorPaths.get(d);
        if (path == null) return refused("readDescriptor", "not a descriptor of this link");
        mBusy = BluetoothBridge.gattRead(path, true, new BluetoothBridge.GattReply() {
            @Override public void done(final int status, final byte[] value) {
                operationDone();
                post(new Runnable() {
                    @Override public void run() {
                        mCallback.onDescriptorRead(BluetoothGatt.this, d, status, value);
                    }
                });
            }
        });
        return mBusy || refused("readDescriptor", "the daemon did not take it");
    }

    @Deprecated public boolean writeDescriptor(BluetoothGattDescriptor d) {
        final byte[] value = d != null ? d.getValue() : null;
        return value != null && writeDescriptor(d, value) == BluetoothStatusCodes.SUCCESS;
    }

    public synchronized int writeDescriptor(final BluetoothGattDescriptor d, byte[] value) {
        if (d == null || value == null) throw new IllegalArgumentException("null argument");
        if (mState != BluetoothProfile.STATE_CONNECTED) {
            refused("writeDescriptor", "not connected");
            return BluetoothStatusCodes.ERROR_PROFILE_SERVICE_NOT_BOUND;
        }
        if (mBusy) {
            refused("writeDescriptor", "another operation is under way");
            return BluetoothStatusCodes.ERROR_GATT_WRITE_REQUEST_BUSY;
        }
        final byte[] written = value.clone();
        final BluetoothGattCharacteristic c = d.getCharacteristic();
        final String characteristicPath = mCharacteristicPaths.get(c);
        final boolean configuration =
                CLIENT_CONFIGURATION.equals(d.getUuid()) && characteristicPath != null;
        final BluetoothBridge.GattReply reply = new BluetoothBridge.GattReply() {
            @Override public void done(final int status, byte[] unused) {
                synchronized (BluetoothGatt.this) {
                    mBusy = false;
                    if (configuration && status == GATT_SUCCESS) mConfigured.put(c, written);
                }
                post(new Runnable() {
                    @Override public void run() {
                        mCallback.onDescriptorWrite(BluetoothGatt.this, d, status);
                    }
                });
            }
        };
        if (configuration) {
            // The daemon writes the descriptor when its notifications are turned on or off.
            final boolean enable = written.length > 0 && written[0] != 0;
            mBusy = BluetoothBridge.gattNotify(characteristicPath, enable, reply);
        } else {
            final String path = mDescriptorPaths.get(d);
            if (path == null) {
                refused("writeDescriptor", "not a descriptor of this link");
                return BluetoothStatusCodes.ERROR_PROFILE_SERVICE_NOT_BOUND;
            }
            mBusy = BluetoothBridge.gattWrite(path, true, written,
                    BluetoothBridge.WRITE_REQUEST, reply);
        }
        if (mBusy) return BluetoothStatusCodes.SUCCESS;
        refused("writeDescriptor", "the daemon did not take it");
        return BluetoothStatusCodes.ERROR_UNKNOWN;
    }

    // Whether the app is told of this characteristic's notifications. As on Android, nothing
    // is sent to the device: writing the client configuration descriptor does that.
    public synchronized boolean setCharacteristicNotification(BluetoothGattCharacteristic c,
            boolean enable) {
        if (mState != BluetoothProfile.STATE_CONNECTED) {
            return refused("setCharacteristicNotification", "not connected");
        }
        if (!mCharacteristicPaths.containsKey(c)) {
            return refused("setCharacteristicNotification", "not a characteristic of this link");
        }
        if (enable) mWanted.add(c); else mWanted.remove(c);
        return true;
    }

    // Reliable writes. The daemon runs the prepare-and-execute sequence itself, one
    // characteristic to a call, so the writes of a transaction are kept here and sent at
    // executeReliableWrite, each as a reliable write, in the order they were made. The device
    // checks each one; they are not one atomic step across characteristics, and one that
    // fails ends the transaction with those before it already made.
    public synchronized boolean beginReliableWrite() {
        if (mState != BluetoothProfile.STATE_CONNECTED) {
            return refused("beginReliableWrite", "not connected");
        }
        if (mReliable != null) return refused("beginReliableWrite", "one is already begun");
        mReliable = new ArrayList<>();
        return true;
    }

    public synchronized boolean executeReliableWrite() {
        if (mState != BluetoothProfile.STATE_CONNECTED) {
            return refused("executeReliableWrite", "not connected");
        }
        if (mReliable == null) return refused("executeReliableWrite", "none was begun");
        if (mBusy) return refused("executeReliableWrite", "another operation is under way");
        final List<Object[]> writes = mReliable;
        mReliable = null;
        mBusy = true;
        sendReliable(writes, 0);
        return true;
    }

    private void sendReliable(final List<Object[]> writes, final int index) {
        if (index >= writes.size()) {
            reliableDone(GATT_SUCCESS);
            return;
        }
        final Object[] w = writes.get(index);
        final boolean started = BluetoothBridge.gattWrite((String) w[1], false, (byte[]) w[2],
                BluetoothBridge.WRITE_RELIABLE, new BluetoothBridge.GattReply() {
                    @Override public void done(int status, byte[] unused) {
                        if (status != GATT_SUCCESS) reliableDone(status);
                        else sendReliable(writes, index + 1);
                    }
                });
        if (!started) {
            refused("executeReliableWrite", "the daemon did not take a write");
            reliableDone(GATT_FAILURE);
        }
    }

    private void reliableDone(final int status) {
        operationDone();
        post(new Runnable() {
            @Override public void run() {
                mCallback.onReliableWriteCompleted(BluetoothGatt.this, status);
            }
        });
    }

    public synchronized void abortReliableWrite() { mReliable = null; }
    @Deprecated public void abortReliableWrite(BluetoothDevice device) { abortReliableWrite(); }

    // Android takes the request whenever the client is open, and answers only for a link
    // that is up. An app may ask while its connection is still being made.
    public synchronized boolean readRemoteRssi() {
        if (mClosed) return false;
        if (mState != BluetoothProfile.STATE_CONNECTED) return true;
        final int rssi = BluetoothBridge.deviceRssi(mDevice.getAddress());
        post(new Runnable() {
            @Override public void run() {
                // The daemon has a signal strength only for a device it hears in a scan.
                if (rssi == 127) mCallback.onReadRemoteRssi(BluetoothGatt.this, 0, GATT_FAILURE);
                else mCallback.onReadRemoteRssi(BluetoothGatt.this, rssi, GATT_SUCCESS);
            }
        });
        return true;
    }

    public synchronized boolean requestMtu(int mtu) {
        if (mState != BluetoothProfile.STATE_CONNECTED) {
            return refused("requestMtu", "not connected");
        }
        final int negotiated = BluetoothBridge.gattMtu(mDevice.getAddress());
        post(new Runnable() {
            @Override public void run() {
                mCallback.onMtuChanged(BluetoothGatt.this,
                        negotiated > 0 ? negotiated : DEFAULT_MTU, GATT_SUCCESS);
            }
        });
        return true;
    }

    public synchronized boolean requestConnectionPriority(int connectionPriority) {
        if (connectionPriority < CONNECTION_PRIORITY_BALANCED
                || connectionPriority > CONNECTION_PRIORITY_LOW_POWER) {
            throw new IllegalArgumentException("connectionPriority not within valid range");
        }
        return mState == BluetoothProfile.STATE_CONNECTED;
    }

    // The PHY is the daemon's and the controller's: there is no asking for one and no reading
    // the one in use. Both say so, with LE 1M, which every link can use, as the value.
    public synchronized void setPreferredPhy(int txPhy, int rxPhy, int phyOptions) {
        if (mState != BluetoothProfile.STATE_CONNECTED) return;
        refused("setPreferredPhy", "the PHY is the daemon's; answered not supported");
        post(new Runnable() {
            @Override public void run() {
                mCallback.onPhyUpdate(BluetoothGatt.this, BluetoothDevice.PHY_LE_1M,
                        BluetoothDevice.PHY_LE_1M, GATT_REQUEST_NOT_SUPPORTED);
            }
        });
    }

    public synchronized void readPhy() {
        if (mState != BluetoothProfile.STATE_CONNECTED) return;
        refused("readPhy", "the PHY is the daemon's; answered not supported");
        post(new Runnable() {
            @Override public void run() {
                mCallback.onPhyRead(BluetoothGatt.this, BluetoothDevice.PHY_LE_1M,
                        BluetoothDevice.PHY_LE_1M, GATT_REQUEST_NOT_SUPPORTED);
            }
        });
    }

    // BluetoothProfile's own queries are not for a GATT link; BluetoothManager answers them.
    @Deprecated @Override public int getConnectionState(BluetoothDevice device) {
        throw new UnsupportedOperationException("Use BluetoothManager#getConnectionState instead.");
    }
    @Deprecated @Override public List<BluetoothDevice> getConnectedDevices() {
        throw new UnsupportedOperationException("Use BluetoothManager#getConnectedDevices instead.");
    }
    @Deprecated @Override public List<BluetoothDevice> getDevicesMatchingConnectionStates(
            int[] states) {
        throw new UnsupportedOperationException(
                "Use BluetoothManager#getDevicesMatchingConnectionStates instead.");
    }
}
