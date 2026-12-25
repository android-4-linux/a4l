// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; android.bluetooth and android.bluetooth.le as the
// Android SDK documents them. No GPL-3.0 sources.
//
// For the bluetooth-gatt test, against tests/fixtures/bluez_mock.py. Scans for the mock's
// device by its service, connects, discovers, reads, writes and reads back, reads a
// descriptor, is refused a read, turns notifications on the Android way and waits for one,
// asks for the MTU, pairs and disconnects; it is also told of the device by ACTION_FOUND,
// and runs a batched, a first-match and match-lost, and an opportunistic scan. Each step
// logs "BTGATT: <name> ok" or
// "BTGATT: <name> FAIL <what>"; "BTGATT: done" ends it, after the first failure or the last
// step.
package com.acl.btgatt;

import android.app.Activity;
import android.bluetooth.BluetoothAdapter;
import android.bluetooth.BluetoothDevice;
import android.bluetooth.BluetoothGatt;
import android.bluetooth.BluetoothGattCallback;
import android.bluetooth.BluetoothGattCharacteristic;
import android.bluetooth.BluetoothGattDescriptor;
import android.bluetooth.BluetoothGattService;
import android.bluetooth.BluetoothManager;
import android.bluetooth.BluetoothProfile;
import android.bluetooth.le.BluetoothLeScanner;
import android.bluetooth.le.ScanCallback;
import android.bluetooth.le.ScanFilter;
import android.bluetooth.le.ScanRecord;
import android.bluetooth.le.ScanResult;
import android.bluetooth.le.ScanSettings;
import android.os.Bundle;
import android.os.ParcelUuid;
import android.util.Log;
import java.util.Arrays;
import java.util.Collections;
import java.util.UUID;

public class Main extends Activity {
    static UUID uuid(String short16) {
        return UUID.fromString("0000" + short16 + "-0000-1000-8000-00805f9b34fb");
    }
    static final UUID BATTERY = uuid("180f"), LEVEL = uuid("2a19"), CCC = uuid("2902");
    static final UUID TEST = uuid("fff0"), STORE = uuid("fff1"), LOCKED = uuid("fff2");
    static final UUID DESCRIPTION = uuid("2901");

    BluetoothManager manager;
    BluetoothLeScanner scanner;
    boolean found, finished, wroteStore;

    void ok(String step) { Log.i("acl", "BTGATT: " + step + " ok"); }
    synchronized void fail(String step, String what) {
        Log.i("acl", "BTGATT: " + step + " FAIL " + what);
        finish("failed");
    }
    synchronized void finish(String why) {
        if (finished) return;
        finished = true;
        Log.i("acl", "BTGATT: done");
    }

    final ScanCallback other = new ScanCallback() {
        @Override public void onScanResult(int type, ScanResult result) {
            fail("scan", "a device its filter does not match was reported");
        }
    };

    // What a scan's settings ask for. Results collected and handed over together:
    final ScanCallback batched = new ScanCallback() {
        @Override public void onScanResult(int type, ScanResult result) {
            fail("batch", "a result came on its own");
        }
        @Override public void onBatchScanResults(java.util.List<ScanResult> results) {
            scanner.stopScan(this);
            if (results.size() == 1
                    && "AA:BB:CC:00:11:22".equals(results.get(0).getDevice().getAddress())) {
                ok("batch");
            } else {
                fail("batch", results.size() + " results");
            }
        }
    };
    // The device reported once when first heard, and once when it is heard no more (it
    // stops advertising when it is connected to).
    boolean lost;
    final ScanCallback firstAndLost = new ScanCallback() {
        int firsts;
        @Override public void onScanResult(int type, ScanResult result) {
            if (type == ScanSettings.CALLBACK_TYPE_FIRST_MATCH) {
                if (++firsts == 1) ok("first");
                else fail("first", "reported " + firsts + " times");
            } else if (type == ScanSettings.CALLBACK_TYPE_MATCH_LOST && firsts == 1) {
                scanner.stopScan(this);
                ok("lost");
                lost = true;
            } else {
                fail("lost", "callback type " + type + " after " + firsts + " first matches");
            }
        }
    };
    // A scan that starts none of its own hears what the others do.
    final ScanCallback opportunistic = new ScanCallback() {
        boolean heard;
        @Override public void onScanResult(int type, ScanResult result) {
            if (!heard) ok("opportunistic");
            heard = true;
            scanner.stopScan(this);
        }
    };

    final ScanCallback scan = new ScanCallback() {
        @Override public void onScanResult(int callbackType, ScanResult result) {
            if (found) return;
            found = true;
            // The scan ends with its last callback.
            scanner.stopScan(this);
            scanner.stopScan(other);
            ScanRecord r = result.getScanRecord();
            byte[] maker = r != null ? r.getManufacturerSpecificData(0x06D5) : null;
            byte[] data = r != null ? r.getServiceData(new ParcelUuid(BATTERY)) : null;
            if (r == null || !"a4l-mock".equals(r.getDeviceName())) fail("scan", "name");
            else if (result.getDevice().getType() != BluetoothDevice.DEVICE_TYPE_LE) {
                fail("scan", "type " + result.getDevice().getType());
            }
            else if (result.getRssi() != -55 && result.getRssi() != -54) {
                fail("scan", "rssi " + result.getRssi());
            } else if (r.getTxPowerLevel() != 4) fail("scan", "tx power " + r.getTxPowerLevel());
            else if (maker == null || !Arrays.equals(maker, new byte[] {1, 2})) {
                fail("scan", "manufacturer data");
            } else if (data == null || !Arrays.equals(data, new byte[] {42})) {
                fail("scan", "service data");
            } else if (r.getAdvertiseFlags() != 6) {
                fail("scan", "flags " + r.getAdvertiseFlags());
            } else if (!Arrays.equals(r.getAdvertisingDataMap().get(0x19),
                    new byte[] {0x40, 0x03})) {
                fail("scan", "appearance");
            } else if (!Arrays.equals(r.getAdvertisingDataMap().get(0x24),
                    new byte[] {0x17, 0x2F})) {
                fail("scan", "the field the daemon passed on unparsed");
            } else if (r.getBytes()[0] != 2 || r.getBytes()[1] != 1 || r.getBytes()[2] != 6
                    || (r.getBytes()[3] == 2 && r.getBytes()[4] == 1)) {
                fail("scan", "the flags are not first, once");
            } else if (!"AA:BB:CC:00:11:22".equals(result.getDevice().getAddress())) {
                fail("scan", "address");
            } else {
                ok("scan");
                // The service UUIDs the daemon holds for the device, and none for a device
                // it does not know.
                android.os.ParcelUuid[] uuids = result.getDevice().getUuids();
                BluetoothDevice stranger = BluetoothAdapter.getDefaultAdapter()
                        .getRemoteDevice("00:00:00:00:00:01");
                if (uuids == null || uuids.length != 1
                        || !BATTERY.equals(uuids[0].getUuid())) {
                    fail("uuids", "got " + java.util.Arrays.toString(uuids));
                } else if (stranger.getUuids() != null) {
                    fail("uuids", "an unknown device has UUIDs");
                } else if (!result.getDevice().fetchUuidsWithSdp()) {
                    fail("uuids", "fetchUuidsWithSdp refused");
                }
                BluetoothGatt g = result.getDevice().connectGatt(Main.this, false, gatt);
                // Asked before the link is up: taken, as Android takes it.
                if (g.readRemoteRssi()) ok("rssi");
                else fail("rssi", "refused while connecting");
            }
        }
        @Override public void onScanFailed(int errorCode) { fail("scan", "error " + errorCode); }
    };

    final BluetoothGattCallback gatt = new BluetoothGattCallback() {
        BluetoothGattCharacteristic level, store, locked;

        @Override public void onConnectionStateChange(BluetoothGatt g, int status, int state) {
            if (state == BluetoothProfile.STATE_CONNECTED && status == BluetoothGatt.GATT_SUCCESS) {
                ok("connect");
                if (!g.discoverServices()) fail("discover", "not started");
            } else if (state == BluetoothProfile.STATE_DISCONNECTED && level != null) {
                // The app asked for it: no error.
                if (status != BluetoothGatt.GATT_SUCCESS) {
                    fail("disconnect", "status " + status);
                    return;
                }
                ok("disconnect");
                final BluetoothDevice device = g.getDevice();
                g.close();
                // Connected to again, the device ends the link itself: the status says so.
                device.connectGatt(Main.this, false, new BluetoothGattCallback() {
                    @Override public void onConnectionStateChange(BluetoothGatt again,
                            int status, int state) {
                        if (state == BluetoothProfile.STATE_CONNECTED) return;
                        again.close();
                        if (status != 19) {  // remote user terminated
                            fail("dropped", "status " + status);
                            return;
                        }
                        ok("dropped");
                        // And once more, from a daemon that does not say why.
                        device.connectGatt(Main.this, false, new BluetoothGattCallback() {
                            @Override public void onConnectionStateChange(BluetoothGatt last,
                                    int status, int state) {
                                if (state == BluetoothProfile.STATE_CONNECTED) return;
                                if (status == 133) ok("unexplained");  // GATT_ERROR
                                else fail("unexplained", "status " + status);
                                last.close();
                                // The app ends with a link up that it never drops: a4l
                                // drops it, as Android does when the process goes.
                                device.connectGatt(Main.this, false, new BluetoothGattCallback() {
                                    @Override public void onConnectionStateChange(
                                            BluetoothGatt held, int status, int state) {
                                        // The link going as the process ends is a4l's
                                        // doing, and is not this step's failure.
                                        if (finished) return;
                                        if (state == BluetoothProfile.STATE_CONNECTED) {
                                            ok("held");
                                            finish("end");
                                        } else {
                                            fail("held", "status " + status);
                                        }
                                    }
                                });
                            }
                        });
                    }
                });
            } else {
                fail("connect", "status " + status + " state " + state);
            }
        }

        @Override public void onServicesDiscovered(BluetoothGatt g, int status) {
            BluetoothGattService battery = g.getService(BATTERY), test = g.getService(TEST);
            level = battery != null ? battery.getCharacteristic(LEVEL) : null;
            store = test != null ? test.getCharacteristic(STORE) : null;
            locked = test != null ? test.getCharacteristic(LOCKED) : null;
            final int want = BluetoothGattCharacteristic.PROPERTY_READ
                    | BluetoothGattCharacteristic.PROPERTY_NOTIFY;
            if (status != BluetoothGatt.GATT_SUCCESS || g.getServices().size() != 2) {
                fail("discover", "status " + status + ", " + g.getServices().size() + " services");
            } else if (level == null || store == null || locked == null) {
                fail("discover", "a characteristic is missing");
            } else if (level.getProperties() != want) {
                fail("discover", "level properties " + level.getProperties());
            } else if (level.getDescriptor(CCC) == null || store.getDescriptor(CCC) != null) {
                fail("discover", "client configuration descriptors");
            } else if (store.getDescriptor(DESCRIPTION) == null) {
                fail("discover", "description descriptor");
            } else if (manager.getConnectionState(g.getDevice(), BluetoothProfile.GATT)
                    != BluetoothProfile.STATE_CONNECTED) {
                fail("discover", "the manager says not connected");
            } else {
                ok("discover");
                if (!g.readCharacteristic(level)) fail("read", "not started");
                else if (g.readCharacteristic(store)) fail("read", "a second read was taken");
            }
        }

        @Override public void onCharacteristicRead(BluetoothGatt g, BluetoothGattCharacteristic c,
                byte[] value, int status) {
            if (c == level) {
                if (status != BluetoothGatt.GATT_SUCCESS
                        || !Arrays.equals(value, new byte[] {87})) {
                    fail("read", "status " + status + " value " + Arrays.toString(value));
                    return;
                }
                ok("read");
                store.setWriteType(BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT);
                store.setValue(new byte[] {1, 2, 3});
                if (!g.writeCharacteristic(store)) fail("write", "not started");
            } else if (c == store && Arrays.equals(value, new byte[] {7, 8})) {
                if (status != BluetoothGatt.GATT_SUCCESS) { fail("reliable", "read back"); return; }
                ok("reliable");
                bond(g);
            } else if (c == store) {
                if (status != BluetoothGatt.GATT_SUCCESS
                        || !Arrays.equals(value, new byte[] {1, 2, 3})) {
                    fail("write", "read back status " + status + " " + Arrays.toString(value));
                    return;
                }
                ok("write");
                if (!g.readDescriptor(store.getDescriptor(DESCRIPTION))) {
                    fail("descriptor", "not started");
                }
            } else if (c == locked) {
                if (status != BluetoothGatt.GATT_READ_NOT_PERMITTED) {
                    fail("refused", "status " + status);
                    return;
                }
                ok("refused");
                // Notifications, the Android way: ask to be told, then write the descriptor.
                if (!g.setCharacteristicNotification(level, true)) {
                    fail("notify", "setCharacteristicNotification");
                    return;
                }
                BluetoothGattDescriptor ccc = level.getDescriptor(CCC);
                ccc.setValue(BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE);
                if (!g.writeDescriptor(ccc)) fail("notify", "descriptor write not started");
            }
        }

        @Override public void onCharacteristicWrite(BluetoothGatt g,
                BluetoothGattCharacteristic c, int status) {
            if (reliable) {
                if (status != BluetoothGatt.GATT_SUCCESS) fail("reliable", "write " + status);
                else if (!g.executeReliableWrite()) fail("reliable", "not executed");
                return;
            }
            if (status != BluetoothGatt.GATT_SUCCESS) fail("write", "status " + status);
            else if (!g.readCharacteristic(store)) fail("write", "read back not started");
        }

        @Override public void onDescriptorRead(BluetoothGatt g, BluetoothGattDescriptor d,
                int status, byte[] value) {
            if (status != BluetoothGatt.GATT_SUCCESS || !Arrays.equals(value, "a4l".getBytes())) {
                fail("descriptor", "status " + status + " value " + Arrays.toString(value));
                return;
            }
            ok("descriptor");
            if (!g.readCharacteristic(locked)) fail("refused", "not started");
        }

        boolean subscribed, notified;
        @Override public void onDescriptorWrite(BluetoothGatt g, BluetoothGattDescriptor d,
                int status) {
            if (status != BluetoothGatt.GATT_SUCCESS) fail("notify", "descriptor status " + status);
            subscribed = true;
        }

        // The write to the store changed its value at the daemon, and it does not notify:
        // only the level may come here.
        @Override public void onCharacteristicChanged(BluetoothGatt g,
                BluetoothGattCharacteristic c, byte[] value) {
            if (notified) return;
            notified = true;
            if (c != level || value.length != 1 || value[0] < 88) {
                fail("notify", (c == level ? "level" : "another characteristic") + " "
                        + Arrays.toString(value));
                return;
            }
            ok("notify");
            if (!g.requestMtu(185)) fail("mtu", "not started");
        }

        @Override public void onMtuChanged(BluetoothGatt g, int mtu, int status) {
            if (status != BluetoothGatt.GATT_SUCCESS || mtu != 247) {
                fail("mtu", "status " + status + " mtu " + mtu);
                return;
            }
            ok("mtu");
            // A reliable write: nothing reaches the device before it is executed.
            if (!g.beginReliableWrite()) { fail("reliable", "not begun"); return; }
            reliable = true;
            store.setValue(new byte[] {7, 8});
            if (!g.writeCharacteristic(store)) fail("reliable", "write not taken");
        }

        boolean reliable;
        @Override public void onReliableWriteCompleted(BluetoothGatt g, int status) {
            reliable = false;
            if (status != BluetoothGatt.GATT_SUCCESS) fail("reliable", "status " + status);
            else if (!g.readCharacteristic(store)) fail("reliable", "read back not started");
        }

        // Pair. The device asks for a number to be confirmed; ACL_BT_PAIRING says what a4l
        // answers, and with it unset a4l asks in a dialog, which nobody here answers.
        void bond(final BluetoothGatt g) {
            final String answer = System.getenv("ACL_BT_PAIRING");
            final BluetoothDevice device = g.getDevice();
            registerReceiver(new android.content.BroadcastReceiver() {
                int last = BluetoothDevice.BOND_NONE;
                @Override public void onReceive(android.content.Context c,
                        android.content.Intent i) {
                    final int state = i.getIntExtra(BluetoothDevice.EXTRA_BOND_STATE, -1);
                    final int previous =
                            i.getIntExtra(BluetoothDevice.EXTRA_PREVIOUS_BOND_STATE, -1);
                    if (previous != last) {
                        fail("bond", "previous state " + previous + ", was " + last);
                        return;
                    }
                    last = state;
                    final int want = "accept".equals(answer) ? BluetoothDevice.BOND_BONDED
                            : BluetoothDevice.BOND_NONE;
                    if (state == BluetoothDevice.BOND_BONDING) {
                        // The stand-in pairs at once: by the time this runs on a busy
                        // machine the pairing may be over.
                        final int now = device.getBondState();
                        if (now != BluetoothDevice.BOND_BONDING && now != want) {
                            fail("bond", "getBondState " + now + " while bonding");
                        }
                        return;
                    }
                    if (state != want || device.getBondState() != want) {
                        fail("bond", "ended in " + state + " / " + device.getBondState());
                        return;
                    }
                    ok("bond");
                    // Not before the device was reported lost, some seconds after it was
                    // connected to.
                    new android.os.Handler(getMainLooper()).post(new Runnable() {
                        @Override public void run() {
                            if (lost) g.disconnect();
                            else new android.os.Handler(getMainLooper()).postDelayed(this, 200);
                        }
                    });
                }
            }, new android.content.IntentFilter(BluetoothDevice.ACTION_BOND_STATE_CHANGED));
            if (!device.createBond()) fail("bond", "createBond not started");
            else if (device.createBond()) fail("bond", "a second createBond was taken");
        }
    };

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        manager = (BluetoothManager) getSystemService("bluetooth");
        BluetoothAdapter adapter = manager != null ? manager.getAdapter() : null;
        // fetchUuidsWithSdp's answer.
        registerReceiver(new android.content.BroadcastReceiver() {
            @Override public void onReceive(android.content.Context c,
                    android.content.Intent intent) {
                BluetoothDevice d = intent.getParcelableExtra(BluetoothDevice.EXTRA_DEVICE);
                android.os.Parcelable[] u =
                        intent.getParcelableArrayExtra(BluetoothDevice.EXTRA_UUID);
                if (d == null || !"AA:BB:CC:00:11:22".equals(d.getAddress())) {
                    fail("uuids", "broadcast for device " + d);
                } else if (u == null || u.length != 1
                        || !BATTERY.equals(((android.os.ParcelUuid) u[0]).getUuid())) {
                    fail("uuids", "broadcast " + java.util.Arrays.toString(u));
                } else {
                    ok("uuids");
                }
            }
        }, new android.content.IntentFilter(BluetoothDevice.ACTION_UUID));
        // The device's first appearance is also broadcast, as a classic discovery's is.
        registerReceiver(new android.content.BroadcastReceiver() {
            @Override public void onReceive(android.content.Context c,
                    android.content.Intent intent) {
                BluetoothDevice d = intent.getParcelableExtra(BluetoothDevice.EXTRA_DEVICE);
                if (d != null && "AA:BB:CC:00:11:22".equals(d.getAddress())) ok("found");
                else fail("found", "device " + d);
            }
        }, new android.content.IntentFilter(BluetoothDevice.ACTION_FOUND));
        scanner = adapter != null ? adapter.getBluetoothLeScanner() : null;
        if (scanner == null) {
            fail("scan", "no scanner: the adapter is "
                    + (adapter == null ? "missing" : "in state " + adapter.getState()));
            return;
        }
        // A filter the device does not match must keep it away; then one it matches.
        scanner.startScan(Collections.singletonList(
                        new ScanFilter.Builder().setServiceUuid(new ParcelUuid(TEST)).build()),
                new ScanSettings.Builder().build(), other);
        final java.util.List<ScanFilter> battery = Collections.singletonList(
                new ScanFilter.Builder().setServiceUuid(new ParcelUuid(BATTERY)).build());
        scanner.startScan(battery, new ScanSettings.Builder().setReportDelay(400).build(), batched);
        scanner.startScan(battery, new ScanSettings.Builder().setCallbackType(
                ScanSettings.CALLBACK_TYPE_FIRST_MATCH | ScanSettings.CALLBACK_TYPE_MATCH_LOST)
                .build(), firstAndLost);
        scanner.startScan(null, new ScanSettings.Builder()
                .setScanMode(ScanSettings.SCAN_MODE_OPPORTUNISTIC).build(), opportunistic);
        scanner.startScan(Collections.singletonList(
                        new ScanFilter.Builder().setServiceUuid(new ParcelUuid(BATTERY)).build()),
                new ScanSettings.Builder().setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY).build(),
                scan);
    }
}
