// SPDX-License-Identifier: Apache-2.0
// Provenance: a4l native seam to the svc/bluetooth host BlueZ backend; consumed by the
// clean-room android.bluetooth.* shims. No GPL-3.0 sources.
package org.acl.internal;

import android.bluetooth.BluetoothAdapter;
import android.bluetooth.BluetoothDevice;

/**
 * The native bridge from the clean-room {@code android.bluetooth.*} shims to the a4l
 * svc/bluetooth host BlueZ backend. All values are read off the backend's cached BlueZ object
 * model (adapter power/address/name/discovering + paired devices); mutations call BlueZ. Bound
 * by a4l at host-ART boot under ACL_HAVE_SDBUS; absent -> the defaults below (adapter off).
 */
public final class BluetoothBridge {
    private BluetoothBridge() {}

    static native int nAdapterState();          // BluetoothAdapter.STATE_* (10 off / 12 on)
    static native String nAddress();
    static native String nName();
    static native boolean nIsDiscovering();
    static native String[] nBondedAddresses();
    static native String nDeviceName(String address);
    static native int nDeviceClass(String address);
    static native int nDeviceBondState(String address);  // BluetoothDevice.BOND_* (10/11/12)
    static native String[] nAllDevices();       // paired + discovered (for ACTION_FOUND diffing)
    static native boolean nDeviceConnected(String address);
    static native String[] nA2dpConnected();    // connected devices advertising A2DP
    static native boolean nConnectDevice(String address);
    static native boolean nDisconnectDevice(String address);
    static native boolean nSetPowered(boolean on);
    static native boolean nStartDiscovery();
    static native boolean nStopDiscovery();

    // Safe wrappers (natives absent -> adapter off).
    public static int adapterState() {
        baseline();  // from what the app is told now on, a change is one
        return state();
    }
    private static int state() {
        try { return nAdapterState(); } catch (Throwable t) { return 10 /* STATE_OFF */; }
    }
    public static String address() {
        try { String a = nAddress(); return a != null ? a : ""; } catch (Throwable t) { return ""; }
    }
    public static String name() {
        try { String n = nName(); return n != null ? n : ""; } catch (Throwable t) { return ""; }
    }
    public static boolean isDiscovering() {
        try { return nIsDiscovering(); } catch (Throwable t) { return false; }
    }
    public static String[] bondedAddresses() {
        try { String[] a = nBondedAddresses(); return a != null ? a : new String[0]; }
        catch (Throwable t) { return new String[0]; }
    }
    public static String deviceName(String address) {
        try { String n = nDeviceName(address); return n != null ? n : ""; } catch (Throwable t) { return ""; }
    }
    public static int deviceClass(String address) {
        try { return nDeviceClass(address); } catch (Throwable t) { return 0; }
    }
    public static int deviceBondState(String address) {
        try { return nDeviceBondState(address); } catch (Throwable t) { return 10 /* BOND_NONE */; }
    }
    public static boolean setPowered(boolean on) {
        try { return nSetPowered(on); } catch (Throwable t) { return false; }
    }
    public static boolean startDiscovery() {
        baseline();
        try { return nStartDiscovery(); } catch (Throwable t) { return false; }
    }
    public static boolean stopDiscovery() {
        try { return nStopDiscovery(); } catch (Throwable t) { return false; }
    }
    public static String[] allDevices() {
        try { String[] a = nAllDevices(); return a != null ? a : new String[0]; }
        catch (Throwable t) { return new String[0]; }
    }
    public static boolean deviceConnected(String address) {
        try { return nDeviceConnected(address); } catch (Throwable t) { return false; }
    }
    public static String[] a2dpConnected() {
        try { String[] a = nA2dpConnected(); return a != null ? a : new String[0]; }
        catch (Throwable t) { return new String[0]; }
    }
    public static boolean connectDevice(String address) {
        try { return nConnectDevice(address); } catch (Throwable t) { return false; }
    }
    public static boolean disconnectDevice(String address) {
        try { return nDisconnectDevice(address); } catch (Throwable t) { return false; }
    }

    // ── P2 broadcasts ────────────────────────────────────────────────────────────────────
    // The native svc/bluetooth backend fires onBluetoothChanged() on its event thread when the
    // adapter/devices change; hop to the app main thread and diff against the last-seen state to
    // emit the android.bluetooth ACTION_* broadcasts through the app Context's receiver bus.
    private static android.os.Handler sMain;
    private static volatile boolean sInitialized;
    private static int sPrevState = BluetoothAdapter.STATE_OFF;
    private static boolean sPrevDiscovering;
    private static java.util.HashSet<String> sSeen = new java.util.HashSet<>();

    /** How a broadcast reaches the app's receivers: HostBootstrap.deliverBroadcast. */
    public interface Broadcaster {
        void deliver(android.content.Intent intent);
    }
    private static volatile Broadcaster sBroadcaster;

    // This class is on the boot classpath, for the android.bluetooth shims, and HostBootstrap
    // is on the app's: named from here it does not resolve, and the first adapter change on a
    // machine with a Bluetooth daemon (discovery starting, a device found) threw
    // NoClassDefFoundError on the main thread. HostBootstrap hands its method in at startup.
    public static void setBroadcaster(Broadcaster b) { sBroadcaster = b; }

    /** Whether the app may use Bluetooth in one way: HostPermissions.mayBluetooth. */
    public interface Permissions {
        boolean may(String permission);
    }
    private static volatile Permissions sPermissions;
    // Handed in by HostBootstrap, as the broadcaster is. Before that there is no app.
    public static void setPermissions(Permissions p) { sPermissions = p; }
    public static boolean may(String permission) {
        final Permissions p = sPermissions;
        return p == null || p.may(permission);
    }
    /** As Android does where the app may not: a SecurityException. */
    public static void need(String permission) {
        if (!may(permission)) throw new SecurityException("Need " + permission + " permission");
    }

    private static void broadcast(android.content.Intent intent) {
        final Broadcaster b = sBroadcaster;
        if (b != null) b.deliver(intent);
    }

    /** Called from the native change sink (the event thread). */
    public static void onBluetoothChanged() {
        android.os.Handler h;
        synchronized (BluetoothBridge.class) {
            if (sMain == null) sMain = new android.os.Handler(android.os.Looper.getMainLooper());
            h = sMain;
        }
        h.post(new Runnable() { @Override public void run() { deliverChanges(); } });
    }

    // The world as it is when the app first reads the state, or before a scan this process
    // starts, so that what comes after is a change. An app told that Bluetooth is off waits for
    // the broadcast that it is on. Without it the baseline was the world at the first change the main thread got
    // round to, and on a busy machine that already held the device the scan had found: its
    // ACTION_FOUND was never sent.
    // Its lock is held for the baseline alone, never while a broadcast is delivered.
    private static final Object sBaselineLock = new Object();
    private static void baseline() {
        if (sInitialized) return;
        synchronized (sBaselineLock) {
            if (sInitialized) return;
            final java.util.HashSet<String> now = new java.util.HashSet<>();
            for (String a : allDevices()) now.add(a);
            sPrevState = state();
            sPrevDiscovering = isDiscovering();
            sSeen = now;
            sInitialized = true;
        }
    }

    private static void deliverChanges() {  // main thread
        final int state = state();
        final boolean discovering = isDiscovering();
        final String[] all = allDevices();
        final java.util.HashSet<String> now = new java.util.HashSet<>();
        for (String a : all) now.add(a);

        synchronized (sBaselineLock) {
            if (!sInitialized) {  // baseline; don't replay the current world as "changes"
                sInitialized = true;
                sPrevState = state;
                sPrevDiscovering = discovering;
                sSeen = now;
                return;
            }
        }

        if (state != sPrevState) {
            android.content.Intent i = new android.content.Intent(BluetoothAdapter.ACTION_STATE_CHANGED);
            i.putExtra(BluetoothAdapter.EXTRA_PREVIOUS_STATE, sPrevState);
            i.putExtra(BluetoothAdapter.EXTRA_STATE, state);
            broadcast(i);
            sPrevState = state;
        }
        if (discovering != sPrevDiscovering) {
            broadcast(new android.content.Intent(discovering
                    ? BluetoothAdapter.ACTION_DISCOVERY_STARTED
                    : BluetoothAdapter.ACTION_DISCOVERY_FINISHED));
            sPrevDiscovering = discovering;
        }
        // Newly-seen devices → ACTION_FOUND (getRemoteDevice yields a Parcelable BluetoothDevice),
        // to an app that may look for devices, as on Android.
        final BluetoothAdapter adapter = BluetoothAdapter.getDefaultAdapter();
        final boolean tell = may("android.permission.BLUETOOTH_SCAN");
        for (String addr : all) {
            if (tell && !sSeen.contains(addr)) {
                android.content.Intent i = new android.content.Intent(BluetoothDevice.ACTION_FOUND);
                i.putExtra(BluetoothDevice.EXTRA_DEVICE, adapter.getRemoteDevice(addr));
                i.putExtra(BluetoothDevice.EXTRA_NAME, deviceName(addr));
                broadcast(i);
            }
        }
        sSeen = now;
    }

    // ── LE scan and GATT client (svc/bluetooth: BlueZ discovery with an LE filter, Device1 and
    // the Gatt* objects). The backend reports on its event thread through the on* methods
    // below; each hands the report to whoever registered, and those pass it to the app on a
    // thread of their own. ─────────────────────────────────────────────────────────────────
    static native boolean nLeScanStart();
    static native boolean nLeScanStop();
    static native boolean nGattConnect(String address);
    static native boolean nGattDisconnect(String address);
    static native String[] nGattAttributes(String address);
    static native boolean nGattRead(String path, boolean descriptor, long request);
    static native boolean nGattWrite(String path, boolean descriptor, byte[] value,
            int type, long request);
    static native boolean nGattNotify(String path, boolean enable, long request);
    static native int nGattMtu(String address);
    static native int nDeviceRssi(String address);
    static native int nDeviceType(String address);
    static native String[] nDeviceUuids(String address);

    /** Told of each advertisement while it is registered. On the event thread. */
    public interface ScanListener {
        void onAdvert(android.bluetooth.le.ScanResult result);
    }
    private static final java.util.List<ScanListener> sScanListeners =
            new java.util.concurrent.CopyOnWriteArrayList<>();
    // Of the scan under way: advertisements reported, and the devices they came from.
    private static volatile int sAdverts;
    private static final java.util.Set<String> sHeard =
            java.util.concurrent.ConcurrentHashMap.newKeySet();

    /** Start being told of advertisements; the scan runs while anyone is. False: no scan. */
    public static boolean addScanListener(ScanListener l) {
        synchronized (sScanListeners) {
            if (sScanListeners.isEmpty()) {
                boolean started;
                baseline();
                try { started = nLeScanStart(); } catch (Throwable t) { started = false; }
                if (!started) return false;
                sAdverts = 0;
                sHeard.clear();
                android.util.Log.i("acl.bt", "LE scan started");
            }
            sScanListeners.add(l);
            return true;
        }
    }
    /**
     * Be told of advertisements while someone else's scan runs, without starting one: an
     * opportunistic scan. Nothing is heard while no scan is on.
     */
    public static void addPassiveScanListener(ScanListener l) { sPassiveListeners.add(l); }
    public static void removePassiveScanListener(ScanListener l) { sPassiveListeners.remove(l); }
    private static final java.util.List<ScanListener> sPassiveListeners =
            new java.util.concurrent.CopyOnWriteArrayList<>();

    public static void removeScanListener(ScanListener l) {
        synchronized (sScanListeners) {
            if (!sScanListeners.remove(l) || !sScanListeners.isEmpty()) return;
            try { nLeScanStop(); } catch (Throwable ignored) {}
            // Counts only: what is in range is not the log's to keep.
            android.util.Log.i("acl.bt", "LE scan stopped: " + sAdverts
                    + " advertisement(s) from " + sHeard.size() + " device(s)");
        }
    }

    private static final java.util.UUID BASE_UUID =
            java.util.UUID.fromString("00000000-0000-1000-8000-00805f9b34fb");

    private static void putUuid(java.io.ByteArrayOutputStream out, java.util.UUID u,
            boolean shortForm) {
        if (shortForm) {
            final long v = u.getMostSignificantBits() >>> 32;
            out.write((int) v);
            out.write((int) (v >> 8));
            return;
        }
        for (int i = 0; i < 8; i++) out.write((int) (u.getLeastSignificantBits() >> (8 * i)));
        for (int i = 0; i < 8; i++) out.write((int) (u.getMostSignificantBits() >> (8 * i)));
    }
    // A UUID of the Bluetooth base with a 16-bit value: sent in two bytes.
    private static boolean isShort(java.util.UUID u) {
        return u.getLeastSignificantBits() == BASE_UUID.getLeastSignificantBits()
                && (u.getMostSignificantBits() & 0xFFFF0000FFFFFFFFL)
                        == BASE_UUID.getMostSignificantBits();
    }
    private static void structure(java.io.ByteArrayOutputStream out, int type, byte[] data) {
        if (data.length > 254) return;  // does not fit one structure
        out.write(data.length + 1);
        out.write(type);
        out.write(data, 0, data.length);
    }

    /**
     * Advertising data for the fields BlueZ reports of a device. BlueZ gives the fields and
     * not the bytes it received, and an app reads the bytes (ScanRecord.getBytes, the old
     * onLeScan), so they are written out again in the format the fields came in: the flags,
     * service UUIDs, name, transmit power, appearance, service data and manufacturer data,
     * then any field the daemon passed on unparsed. The order, and the split between
     * advertisement and scan response, are not the device's.
     */
    static byte[] advertisingData(String name, int txPower, String[] uuids, int[] makerIds,
            byte[][] makerData, String[] serviceDataUuids, byte[][] serviceData, int flags,
            int appearance, int[] otherTypes, byte[][] otherData) {
        final java.io.ByteArrayOutputStream out = new java.io.ByteArrayOutputStream();
        if (flags >= 0) structure(out, 0x01, new byte[] {(byte) flags});
        final java.io.ByteArrayOutputStream u16 = new java.io.ByteArrayOutputStream();
        final java.io.ByteArrayOutputStream u128 = new java.io.ByteArrayOutputStream();
        for (String s : uuids) {
            try {
                final java.util.UUID u = java.util.UUID.fromString(s);
                if (isShort(u)) putUuid(u16, u, true); else putUuid(u128, u, false);
            } catch (IllegalArgumentException ignored) {}
        }
        if (u16.size() > 0) structure(out, 0x03, u16.toByteArray());
        if (u128.size() > 0) structure(out, 0x07, u128.toByteArray());
        if (name != null && !name.isEmpty()) {
            structure(out, 0x09, name.getBytes(java.nio.charset.StandardCharsets.UTF_8));
        }
        if (txPower != 127) structure(out, 0x0A, new byte[] {(byte) txPower});
        if (appearance >= 0) {
            structure(out, 0x19, new byte[] {(byte) appearance, (byte) (appearance >> 8)});
        }
        for (int i = 0; i < serviceDataUuids.length; i++) {
            try {
                final java.util.UUID u = java.util.UUID.fromString(serviceDataUuids[i]);
                final java.io.ByteArrayOutputStream d = new java.io.ByteArrayOutputStream();
                final boolean shortForm = isShort(u);
                putUuid(d, u, shortForm);
                d.write(serviceData[i], 0, serviceData[i].length);
                structure(out, shortForm ? 0x16 : 0x21, d.toByteArray());
            } catch (IllegalArgumentException ignored) {}
        }
        for (int i = 0; i < makerIds.length; i++) {
            final java.io.ByteArrayOutputStream d = new java.io.ByteArrayOutputStream();
            d.write(makerIds[i]);
            d.write(makerIds[i] >> 8);
            d.write(makerData[i], 0, makerData[i].length);
            structure(out, 0xFF, d.toByteArray());
        }
        // What the daemon passed on unparsed, but for the fields written above: a daemon may
        // list those here too.
        for (int i = 0; i < otherTypes.length; i++) {
            final int t = otherTypes[i] & 0xFF;
            final boolean written = t == 0x01 || (t >= 0x02 && t <= 0x0A) || t == 0x16
                    || t == 0x19 || t == 0x20 || t == 0x21 || t == 0xFF;
            if (!written) structure(out, t, otherData[i]);
        }
        return out.toByteArray();
    }

    static void onLeAdvert(String address, String name, int rssi, int txPower, boolean random,
            String[] uuids, int[] makerIds, byte[][] makerData, String[] serviceDataUuids,
            byte[][] serviceData, int flags, int appearance, int[] otherTypes,
            byte[][] otherData) {
        if (sScanListeners.isEmpty()) return;
        if (sAdverts++ == 0) android.util.Log.i("acl.bt", "LE scan: first advertisement");
        sHeard.add(address);
        final android.bluetooth.le.ScanRecord record =
                android.bluetooth.le.ScanRecord.parseFromBytes(advertisingData(name, txPower,
                        uuids, makerIds, makerData, serviceDataUuids, serviceData, flags,
                        appearance, otherTypes, otherData));
        final android.bluetooth.le.ScanResult result = new android.bluetooth.le.ScanResult(
                BluetoothAdapter.getDefaultAdapter().getRemoteDevice(address),
                0x11 /* legacy, connectable: BlueZ does not say */, BluetoothDevice.PHY_LE_1M,
                android.bluetooth.le.ScanResult.PHY_UNUSED,
                android.bluetooth.le.ScanResult.SID_NOT_PRESENT, txPower, rssi,
                android.bluetooth.le.ScanResult.PERIODIC_INTERVAL_NOT_PRESENT, record,
                android.os.SystemClock.elapsedRealtimeNanos());
        for (java.util.List<ScanListener> ls : java.util.Arrays.asList(sScanListeners,
                sPassiveListeners)) {
            for (ScanListener l : ls) {
                try { l.onAdvert(result); } catch (Throwable t) {
                    System.err.println("acl BluetoothBridge: scan listener: " + t);
                }
            }
        }
    }

    /** Told of one device's link and notifications while registered. On the event thread. */
    public interface GattListener {
        // `reason`: why a link went, as BluetoothGattCallback's status, or 0 where the
        // daemon did not say.
        void onLink(boolean connected, boolean resolved, int reason);
        void onConnectFailed();
        void onChanged(String path, byte[] value);
    }
    private static final java.util.Map<String, java.util.List<GattListener>> sGattListeners =
            new java.util.concurrent.ConcurrentHashMap<>();

    public static void addGattListener(String address, GattListener l) {
        sGattListeners.computeIfAbsent(address,
                k -> new java.util.concurrent.CopyOnWriteArrayList<>()).add(l);
    }
    /** True if that was the device's last listener. */
    public static boolean removeGattListener(String address, GattListener l) {
        final java.util.List<GattListener> ls = sGattListeners.get(address);
        if (ls == null) return true;
        ls.remove(l);
        return ls.isEmpty();
    }

    static void onGattLink(String address, boolean connected, boolean resolved,
            int reason) {
        final java.util.List<GattListener> ls = sGattListeners.get(address);
        if (ls != null) for (GattListener l : ls) l.onLink(connected, resolved, reason);
        // A GATT server is told of every device's link, whichever side made it.
        for (ServerListener l : sServers) l.onLink(address, connected);
    }
    static void onGattConnectFailed(String address) {
        final java.util.List<GattListener> ls = sGattListeners.get(address);
        if (ls != null) for (GattListener l : ls) l.onConnectFailed();
    }
    // An attribute's path begins with its device's, which no listener is keyed by; there are
    // few listeners, and each knows its own paths.
    static void onGattChanged(String path, byte[] value) {
        for (java.util.List<GattListener> ls : sGattListeners.values()) {
            for (GattListener l : ls) l.onChanged(path, value);
        }
    }

    /** The outcome of one read or write. On the event thread. */
    public interface GattReply {
        void done(int status, byte[] value);
    }
    private static final java.util.Map<Long, GattReply> sReplies =
            new java.util.concurrent.ConcurrentHashMap<>();
    private static final java.util.concurrent.atomic.AtomicLong sNextRequest =
            new java.util.concurrent.atomic.AtomicLong(1);

    private static long expect(GattReply reply) {
        final long id = sNextRequest.getAndIncrement();
        sReplies.put(id, reply);
        return id;
    }
    static void onGattRead(long request, int status, byte[] value) {
        final GattReply r = sReplies.remove(request);
        if (r != null) r.done(status, value != null ? value : new byte[0]);
    }
    static void onGattWritten(long request, int status) {
        final GattReply r = sReplies.remove(request);
        if (r != null) r.done(status, null);
    }

    public static boolean gattConnect(String address) {
        try { return nGattConnect(address); } catch (Throwable t) { return false; }
    }
    public static boolean gattDisconnect(String address) {
        try { return nGattDisconnect(address); } catch (Throwable t) { return false; }
    }
    public static String[] gattAttributes(String address) {
        try { String[] a = nGattAttributes(address); return a != null ? a : new String[0]; }
        catch (Throwable t) { return new String[0]; }
    }
    public static boolean gattRead(String path, boolean descriptor, GattReply reply) {
        final long id = expect(reply);
        boolean started;
        try { started = nGattRead(path, descriptor, id); } catch (Throwable t) { started = false; }
        if (!started) sReplies.remove(id);
        return started;
    }
    /** How a characteristic is written, as svc/bluetooth's IBtBackend::WriteType. */
    public static final int WRITE_COMMAND = 0, WRITE_REQUEST = 1, WRITE_RELIABLE = 2;

    public static boolean gattWrite(String path, boolean descriptor, byte[] value,
            int type, GattReply reply) {
        final long id = expect(reply);
        boolean started;
        try { started = nGattWrite(path, descriptor, value, type, id); }
        catch (Throwable t) { started = false; }
        if (!started) sReplies.remove(id);
        return started;
    }
    public static boolean gattNotify(String path, boolean enable, GattReply reply) {
        final long id = expect(reply);
        boolean started;
        try { started = nGattNotify(path, enable, id); } catch (Throwable t) { started = false; }
        if (!started) sReplies.remove(id);
        return started;
    }
    public static int gattMtu(String address) {
        try { return nGattMtu(address); } catch (Throwable t) { return 0; }
    }
    /**
     * The service UUIDs the daemon holds for the device, as strings, or null where it does
     * not know the device or has none for it.
     */
    public static String[] deviceUuids(String address) {
        try { return nDeviceUuids(address); } catch (Throwable t) { return null; }
    }
    /** ACTION_UUID for the device, with the UUIDs given (null for none), on the main thread. */
    public static void uuidsFound(BluetoothDevice device, android.os.ParcelUuid[] uuids) {
        final android.content.Intent i = new android.content.Intent(BluetoothDevice.ACTION_UUID);
        i.putExtra(BluetoothDevice.EXTRA_DEVICE, device);
        i.putExtra(BluetoothDevice.EXTRA_UUID, uuids);
        mainHandler().post(new Runnable() { @Override public void run() { broadcast(i); } });
    }
    /** BluetoothDevice.DEVICE_TYPE_*: 0 for a device the daemon does not know. */
    public static int deviceType(String address) {
        try { return nDeviceType(address); } catch (Throwable t) { return 0; }
    }
    /** The device's last RSSI, or 127 if not known. */
    public static int deviceRssi(String address) {
        try { return nDeviceRssi(address); } catch (Throwable t) { return 127; }
    }

    // ── Bonding (svc/bluetooth: Device1.Pair, with a4l as BlueZ's pairing agent). The steps of
    // a pairing that are the user's (confirm a number, type one) go to a PairingUi, which
    // HostBootstrap provides as a dialog over the app, as Android's are the system's and not
    // the app's. ───────────────────────────────────────────────────────────────────────────
    static native boolean nPair(String address);
    static native boolean nCancelPairing(String address);
    static native void nPairingAnswer(long id, boolean accept, String text);

    /** The kinds of step, as svc/bluetooth's PairingRequest::Kind. */
    public static final int PAIRING_CONFIRM = 0, PAIRING_ENTER_PASSKEY = 1,
            PAIRING_ENTER_PIN = 2, PAIRING_SHOW_PASSKEY = 3, PAIRING_SHOW_PIN = 4,
            PAIRING_CONSENT = 5;

    /** Shows a pairing step to the user and answers it with pairingAnswer. Main thread. */
    public interface PairingUi {
        void ask(long id, String address, String name, int kind, int passkey, String pin);
        /** The daemon withdrew every step still open. */
        void dismiss();
    }
    private static volatile PairingUi sPairingUi;
    public static void setPairingUi(PairingUi ui) { sPairingUi = ui; }

    private static final java.util.Set<String> sBonding =
            java.util.concurrent.ConcurrentHashMap.newKeySet();

    private static android.os.Handler mainHandler() {
        synchronized (BluetoothBridge.class) {
            if (sMain == null) sMain = new android.os.Handler(android.os.Looper.getMainLooper());
            return sMain;
        }
    }

    private static void bondStateChanged(String address, int previous, int state) {
        final android.content.Intent i =
                new android.content.Intent(BluetoothDevice.ACTION_BOND_STATE_CHANGED);
        i.putExtra(BluetoothDevice.EXTRA_DEVICE,
                BluetoothAdapter.getDefaultAdapter().getRemoteDevice(address));
        i.putExtra(BluetoothDevice.EXTRA_PREVIOUS_BOND_STATE, previous);
        i.putExtra(BluetoothDevice.EXTRA_BOND_STATE, state);
        mainHandler().post(new Runnable() { @Override public void run() { broadcast(i); } });
    }

    /** True while a pairing a4l started with the device is under way. */
    public static boolean isBonding(String address) { return sBonding.contains(address); }

    /** Start pairing. False if not started (unknown device, no daemon, or under way). */
    public static boolean pair(String address) {
        // Held until "bonding" is queued, and taken by onBondDone: a pairing that ends at
        // once must not have its outcome broadcast ahead of its start.
        synchronized (sBondOrder) {
            if (!sBonding.add(address)) return false;
            boolean started;
            try { started = nPair(address); } catch (Throwable t) { started = false; }
            if (!started) {
                sBonding.remove(address);
                return false;
            }
            bondStateChanged(address, 10 /* BOND_NONE */, 11 /* BOND_BONDING */);
            return true;
        }
    }
    private static final Object sBondOrder = new Object();

    public static boolean cancelPairing(String address) {
        try { return nCancelPairing(address); } catch (Throwable t) { return false; }
    }

    public static void pairingAnswer(long id, boolean accept, String text) {
        try { nPairingAnswer(id, accept, text != null ? text : ""); } catch (Throwable ignored) {}
    }

    static void onBondDone(String address, boolean bonded) {
        android.util.Log.i("acl.bt", bonded ? "paired" : "pairing failed");
        synchronized (sBondOrder) {
            sBonding.remove(address);
            bondStateChanged(address, 11, bonded ? 12 /* BOND_BONDED */ : 10);
        }
    }

    // ACL_BT_PAIRING=accept or =reject answers the yes-or-no steps with no dialog, for a
    // machine with nobody at it and for tests. Steps that need something typed are refused.
    static void onPairingRequest(final long id, final String address, final int kind,
            final int passkey, final String pin) {
        final boolean answered = kind == PAIRING_CONFIRM || kind == PAIRING_CONSENT
                || kind == PAIRING_ENTER_PASSKEY || kind == PAIRING_ENTER_PIN;
        final String auto = System.getenv("ACL_BT_PAIRING");
        if (auto != null && !auto.isEmpty()) {
            final boolean yesNo = kind == PAIRING_CONFIRM || kind == PAIRING_CONSENT;
            android.util.Log.i("acl.bt", "pairing step " + kind + " answered by ACL_BT_PAIRING");
            if (answered) pairingAnswer(id, yesNo && auto.equals("accept"), "");
            return;
        }
        final PairingUi ui = sPairingUi;
        if (ui == null) {
            if (answered) pairingAnswer(id, false, "");
            return;
        }
        final String name = deviceName(address);
        mainHandler().post(new Runnable() {
            @Override public void run() { ui.ask(id, address, name, kind, passkey, pin); }
        });
    }

    static void onPairingCancelled() {
        final PairingUi ui = sPairingUi;
        if (ui == null) return;
        mainHandler().post(new Runnable() { @Override public void run() { ui.dismiss(); } });
    }

    // ── Peripheral role (svc/bluetooth: an advertisement and GATT services that a4l serves on
    // the bus for BlueZ's LEAdvertisingManager1 and GattManager1). ─────────────────────────
    static native boolean nAdvertiseStart(long id, boolean connectable, int timeoutSeconds,
            boolean includeName, boolean includeTxPower, String[] uuids, String[] solicitUuids,
            int[] makerIds, byte[][] makerData, String[] serviceDataUuids,
            byte[][] serviceData);
    static native boolean nAdvertiseStop(long id);
    static native boolean nServerAdd(long service, String uuid, boolean primary,
            boolean[] descriptor, int[] index, int[] parent, String[] uuids, int[] properties,
            int[] permissions);
    static native boolean nServerRemove(long service);
    static native void nServerRespond(long request, int status, byte[] value);
    static native boolean nServerNotify(long service, int index, byte[] value);

    /** How an advertisement's start ended: 0, or an AdvertiseCallback.ADVERTISE_FAILED_*. */
    public interface AdvertiseReply {
        void done(int error);
    }
    private static final java.util.Map<Long, AdvertiseReply> sAdvertiseReplies =
            new java.util.concurrent.ConcurrentHashMap<>();

    /** Start advertising. The id to stop it by, or 0 if not started. */
    public static long advertiseStart(boolean connectable, int timeoutSeconds,
            boolean includeName, boolean includeTxPower, String[] uuids, String[] solicitUuids,
            int[] makerIds, byte[][] makerData, String[] serviceDataUuids, byte[][] serviceData,
            AdvertiseReply reply) {
        final long id = sNextRequest.getAndIncrement();
        sAdvertiseReplies.put(id, reply);
        boolean started;
        try {
            started = nAdvertiseStart(id, connectable, timeoutSeconds, includeName,
                    includeTxPower, uuids, solicitUuids, makerIds, makerData, serviceDataUuids,
                    serviceData);
        } catch (Throwable t) {
            started = false;
        }
        if (!started) {
            sAdvertiseReplies.remove(id);
            return 0;
        }
        return id;
    }
    public static void advertiseStop(long id) {
        sAdvertiseReplies.remove(id);
        try { nAdvertiseStop(id); } catch (Throwable ignored) {}
    }
    static void onAdvertising(long id, int error) {
        final AdvertiseReply r = sAdvertiseReplies.remove(id);
        if (r != null) r.done(error);
    }

    /** A GATT server's side of the bridge. On the event thread. */
    public interface ServerListener {
        void onAdded(long service, boolean ok);
        /** request is 0 for a write that wants no answer; address is "" if not known. */
        void onRequest(long request, long service, int index, boolean write, String address,
                int offset, int mtu, byte[] value);
        void onSubscribed(long service, int index, boolean enable);
        void onLink(String address, boolean connected);
    }
    private static final java.util.List<ServerListener> sServers =
            new java.util.concurrent.CopyOnWriteArrayList<>();
    public static void addServerListener(ServerListener l) { sServers.add(l); }
    public static void removeServerListener(ServerListener l) { sServers.remove(l); }

    /** A new id for a service to serve. */
    public static long newServiceId() { return sNextRequest.getAndIncrement(); }

    public static boolean serverAdd(long service, String uuid, boolean primary,
            boolean[] descriptor, int[] index, int[] parent, String[] uuids, int[] properties,
            int[] permissions) {
        try {
            return nServerAdd(service, uuid, primary, descriptor, index, parent, uuids,
                    properties, permissions);
        } catch (Throwable t) {
            return false;
        }
    }
    public static void serverRemove(long service) {
        try { nServerRemove(service); } catch (Throwable ignored) {}
    }
    public static void serverRespond(long request, int status, byte[] value) {
        try { nServerRespond(request, status, value != null ? value : new byte[0]); }
        catch (Throwable ignored) {}
    }
    public static boolean serverNotify(long service, int index, byte[] value) {
        try { return nServerNotify(service, index, value); } catch (Throwable t) { return false; }
    }

    static void onServerAdded(long service, boolean ok) {
        for (ServerListener l : sServers) l.onAdded(service, ok);
    }
    static void onServerRequest(long request, long service, int index, boolean write,
            String address, int offset, int mtu, byte[] value) {
        for (ServerListener l : sServers) {
            l.onRequest(request, service, index, write, address, offset, mtu, value);
        }
    }
    static void onServerSubscribed(long service, int index, boolean enable) {
        for (ServerListener l : sServers) l.onSubscribed(service, index, enable);
    }
}
