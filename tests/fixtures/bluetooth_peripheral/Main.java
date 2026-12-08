// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; android.bluetooth and android.bluetooth.le as the
// Android SDK documents them. No GPL-3.0 sources.
//
// For the bluetooth-peripheral test, against tests/fixtures/bluez_mock.py. Serves a GATT
// service and advertises it; the stand-in daemon then plays a phone that connects, reads,
// writes, reads a descriptor, is refused a read, and turns notifications on, at which the
// fixture notifies. Each step logs "BTPERIPH: <name> ok" or "BTPERIPH: <name> FAIL <what>";
// "BTPERIPH: done" ends it, after the first failure or once the notification is sent.
package com.acl.btperipheral;

import android.app.Activity;
import android.bluetooth.BluetoothDevice;
import android.bluetooth.BluetoothGatt;
import android.bluetooth.BluetoothGattCharacteristic;
import android.bluetooth.BluetoothGattDescriptor;
import android.bluetooth.BluetoothGattServer;
import android.bluetooth.BluetoothGattServerCallback;
import android.bluetooth.BluetoothGattService;
import android.bluetooth.BluetoothManager;
import android.bluetooth.BluetoothProfile;
import android.bluetooth.le.AdvertiseCallback;
import android.bluetooth.le.AdvertiseData;
import android.bluetooth.le.AdvertiseSettings;
import android.bluetooth.le.BluetoothLeAdvertiser;
import android.os.Bundle;
import android.os.ParcelUuid;
import android.util.Log;
import java.util.Arrays;
import java.util.UUID;

public class Main extends Activity {
    static UUID uuid(String short16) {
        return UUID.fromString("0000" + short16 + "-0000-1000-8000-00805f9b34fb");
    }
    static final UUID SERVICE = uuid("fff0"), STORE = uuid("fff1"), LOCKED = uuid("fff2");
    static final UUID DESCRIPTION = uuid("2901"), CCC = uuid("2902");
    static final String PHONE = "11:22:33:44:55:66";
    static final String HEADSET = "11:22:33:44:55:77";

    BluetoothGattServer server;
    BluetoothLeAdvertiser advertiser;
    BluetoothGattCharacteristic store;
    boolean finished;

    void ok(String step) { Log.i("acl", "BTPERIPH: " + step + " ok"); }
    synchronized void fail(String step, String what) {
        Log.i("acl", "BTPERIPH: " + step + " FAIL " + what);
        finish("failed");
    }
    synchronized void finish(String why) {
        if (finished) return;
        finished = true;
        if (advertiser != null) advertiser.stopAdvertising(advertising);
        if (server != null) server.close();
        Log.i("acl", "BTPERIPH: done");
    }

    final AdvertiseCallback advertising = new AdvertiseCallback() {
        @Override public void onStartSuccess(AdvertiseSettings settings) {
            if (settings.isConnectable()) ok("advertise");
            else fail("advertise", "settings");
        }
        @Override public void onStartFailure(int errorCode) {
            fail("advertise", "error " + errorCode);
        }
    };

    final BluetoothGattServerCallback gatt = new BluetoothGattServerCallback() {
        @Override public void onServiceAdded(int status, BluetoothGattService service) {
            if (status != BluetoothGatt.GATT_SUCCESS || server.getService(SERVICE) != service) {
                fail("service", "status " + status);
                return;
            }
            ok("service");
            advertiser.startAdvertising(
                    new AdvertiseSettings.Builder().setConnectable(true).build(),
                    new AdvertiseData.Builder().addServiceUuid(new ParcelUuid(SERVICE))
                            .addManufacturerData(0x06D5, new byte[] {1}).build(),
                    new AdvertiseData.Builder().setIncludeDeviceName(true).build(),
                    advertising);
        }

        @Override public void onConnectionStateChange(BluetoothDevice device, int status,
                int newState) {
            if (newState != BluetoothProfile.STATE_CONNECTED) return;
            // The daemon has both a class and advertising flags for the phone, a class and
            // no advertising for the headset, and has never heard of the other address.
            android.bluetooth.BluetoothAdapter adapter =
                    android.bluetooth.BluetoothAdapter.getDefaultAdapter();
            int stranger = adapter.getRemoteDevice("00:00:00:00:00:01").getType();
            int headset = adapter.getRemoteDevice(HEADSET).getType();
            if (!PHONE.equals(device.getAddress())) fail("connected", "device " + device);
            else if (device.getType() != BluetoothDevice.DEVICE_TYPE_DUAL) {
                fail("connected", "type " + device.getType());
            } else if (headset != BluetoothDevice.DEVICE_TYPE_CLASSIC) {
                fail("connected", "a classic-only device has type " + headset);
            } else if (stranger != BluetoothDevice.DEVICE_TYPE_UNKNOWN) {
                fail("connected", "an unknown device has type " + stranger);
            } else ok("connected");
        }

        @Override public void onMtuChanged(BluetoothDevice device, int mtu) {
            if (mtu == 185 && PHONE.equals(device.getAddress())) ok("mtu");
            else fail("mtu", mtu + " for " + device);
        }

        @Override public void onCharacteristicReadRequest(BluetoothDevice device, int requestId,
                int offset, BluetoothGattCharacteristic c) {
            if (!PHONE.equals(device.getAddress()) || offset != 0 || requestId == 0) {
                fail("read", "device " + device + " offset " + offset + " id " + requestId);
            } else if (LOCKED.equals(c.getUuid())) {
                server.sendResponse(device, requestId, BluetoothGatt.GATT_READ_NOT_PERMITTED,
                        0, null);
                ok("refuse");
            } else if (c == store) {
                server.sendResponse(device, requestId, BluetoothGatt.GATT_SUCCESS, 0,
                        new byte[] {1, 2, 3});
                ok("read");
            } else {
                fail("read", "characteristic " + c.getUuid());
            }
        }

        @Override public void onCharacteristicWriteRequest(BluetoothDevice device,
                int requestId, BluetoothGattCharacteristic c, boolean preparedWrite,
                boolean responseNeeded, int offset, byte[] value) {
            if (c != store || !responseNeeded || preparedWrite
                    || !Arrays.equals(value, new byte[] {5, 6})) {
                fail("write", Arrays.toString(value) + " response " + responseNeeded);
                return;
            }
            server.sendResponse(device, requestId, BluetoothGatt.GATT_SUCCESS, 0, null);
            ok("write");
        }

        @Override public void onDescriptorReadRequest(BluetoothDevice device, int requestId,
                int offset, BluetoothGattDescriptor d) {
            if (!DESCRIPTION.equals(d.getUuid())) {
                fail("descriptor", "descriptor " + d.getUuid());
                return;
            }
            server.sendResponse(device, requestId, BluetoothGatt.GATT_SUCCESS, 0,
                    "a4l".getBytes());
            ok("descriptor");
        }

        // The phone turned notifications on: told as a write to the client configuration
        // descriptor that wants no answer.
        @Override public void onDescriptorWriteRequest(BluetoothDevice device, int requestId,
                BluetoothGattDescriptor d, boolean preparedWrite, boolean responseNeeded,
                int offset, byte[] value) {
            if (!CCC.equals(d.getUuid()) || d.getCharacteristic() != store || responseNeeded
                    || !Arrays.equals(value, BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE)
                    || !PHONE.equals(device.getAddress())) {
                fail("subscribed", d.getUuid() + " " + Arrays.toString(value) + " " + device);
                return;
            }
            ok("subscribed");
            if (server.notifyCharacteristicChanged(device, store, false, new byte[] {9}) != 0) {
                fail("notified", "not sent");
            }
        }

        @Override public void onNotificationSent(BluetoothDevice device, int status) {
            if (status != BluetoothGatt.GATT_SUCCESS) {
                fail("notified", "status " + status);
                return;
            }
            ok("notified");
            // Let the notification reach the phone before the service goes.
            new android.os.Handler(getMainLooper()).postDelayed(new Runnable() {
                @Override public void run() { finish("end"); }
            }, 500);
        }
    };

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        BluetoothManager manager = (BluetoothManager) getSystemService("bluetooth");
        advertiser = manager.getAdapter().getBluetoothLeAdvertiser();
        if (advertiser == null || !manager.getAdapter().isMultipleAdvertisementSupported()) {
            fail("service", "no advertiser");
            return;
        }
        server = manager.openGattServer(this, gatt);
        BluetoothGattService service =
                new BluetoothGattService(SERVICE, BluetoothGattService.SERVICE_TYPE_PRIMARY);
        store = new BluetoothGattCharacteristic(STORE,
                BluetoothGattCharacteristic.PROPERTY_READ
                        | BluetoothGattCharacteristic.PROPERTY_WRITE
                        | BluetoothGattCharacteristic.PROPERTY_NOTIFY,
                BluetoothGattCharacteristic.PERMISSION_READ
                        | BluetoothGattCharacteristic.PERMISSION_WRITE);
        store.addDescriptor(
                new BluetoothGattDescriptor(DESCRIPTION, BluetoothGattDescriptor.PERMISSION_READ));
        store.addDescriptor(new BluetoothGattDescriptor(CCC,
                BluetoothGattDescriptor.PERMISSION_READ
                        | BluetoothGattDescriptor.PERMISSION_WRITE));
        service.addCharacteristic(store);
        service.addCharacteristic(new BluetoothGattCharacteristic(LOCKED,
                BluetoothGattCharacteristic.PROPERTY_READ,
                BluetoothGattCharacteristic.PERMISSION_READ));
        if (!server.addService(service)) fail("service", "addService not started");
    }
}
