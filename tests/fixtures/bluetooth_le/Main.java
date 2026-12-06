// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture; android.bluetooth and android.bluetooth.le as the
// Android SDK documents them. No GPL-3.0 sources.
//
// For the bluetooth-le test. Uses the LE and GATT classes the way an app does, with no
// Bluetooth daemon: builds a GATT service and reads values back, passes it through a Parcel, parses
// advertising data, matches a scan filter, connects (and must be told it failed), advertises
// (and must be told it is unsupported), and opens a GATT server. Logs "BTLE: <name> ok" or
// "BTLE: <name> FAIL <what>", then "BTLE: done".
package com.acl.btle;

import android.app.Activity;
import android.bluetooth.BluetoothAdapter;
import android.bluetooth.BluetoothDevice;
import android.bluetooth.BluetoothGatt;
import android.bluetooth.BluetoothGattCallback;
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
import android.bluetooth.le.ScanFilter;
import android.bluetooth.le.ScanRecord;
import android.bluetooth.le.ScanResult;
import android.os.Bundle;
import android.os.Handler;
import android.os.Parcel;
import android.os.ParcelUuid;
import android.util.Log;
import java.util.UUID;

public class Main extends Activity {
    static final UUID BATTERY = UUID.fromString("0000180f-0000-1000-8000-00805f9b34fb");
    static final UUID LEVEL = UUID.fromString("00002a19-0000-1000-8000-00805f9b34fb");
    static final UUID CCC = UUID.fromString("00002902-0000-1000-8000-00805f9b34fb");

    static void report(String name, String problem) {
        Log.i("acl", "BTLE: " + name + (problem == null ? " ok" : " FAIL " + problem));
    }

    static BluetoothGattService service() {
        BluetoothGattService s =
                new BluetoothGattService(BATTERY, BluetoothGattService.SERVICE_TYPE_PRIMARY);
        BluetoothGattCharacteristic c = new BluetoothGattCharacteristic(LEVEL,
                BluetoothGattCharacteristic.PROPERTY_READ
                        | BluetoothGattCharacteristic.PROPERTY_NOTIFY,
                BluetoothGattCharacteristic.PERMISSION_READ);
        c.addDescriptor(new BluetoothGattDescriptor(CCC,
                BluetoothGattDescriptor.PERMISSION_READ
                        | BluetoothGattDescriptor.PERMISSION_WRITE));
        s.addCharacteristic(c);
        return s;
    }

    static String model() {
        BluetoothGattService s = service();
        BluetoothGattCharacteristic c = s.getCharacteristic(LEVEL);
        if (c == null || c.getService() != s) return "characteristic not found in its service";
        if (c.getDescriptor(CCC) == null || c.getDescriptor(CCC).getCharacteristic() != c) {
            return "descriptor not found in its characteristic";
        }
        c.setValue(-2, BluetoothGattCharacteristic.FORMAT_SINT16, 0);
        c.setValue(0xFFFE, BluetoothGattCharacteristic.FORMAT_UINT16, 2);
        Integer signed = c.getIntValue(BluetoothGattCharacteristic.FORMAT_SINT16, 0);
        Integer unsigned = c.getIntValue(BluetoothGattCharacteristic.FORMAT_UINT16, 2);
        if (signed == null || signed != -2) return "SINT16 read " + signed;
        if (unsigned == null || unsigned != 0xFFFE) return "UINT16 read " + unsigned;
        if (c.getIntValue(BluetoothGattCharacteristic.FORMAT_UINT32, 2) != null) {
            return "a read past the end was answered";
        }
        c.setValue(123, -1, BluetoothGattCharacteristic.FORMAT_SFLOAT, 0);
        Float f = c.getFloatValue(BluetoothGattCharacteristic.FORMAT_SFLOAT, 0);
        if (f == null || Math.abs(f - 12.3f) > 0.001f) return "SFLOAT read " + f;
        c.setValue("a4l");
        if (!"4l".equals(c.getStringValue(1))) return "string read " + c.getStringValue(1);
        return null;
    }

    static String parcel() {
        Parcel p = Parcel.obtain();
        try {
            service().writeToParcel(p, 0);
            p.setDataPosition(0);
            BluetoothGattService s = BluetoothGattService.CREATOR.createFromParcel(p);
            BluetoothGattCharacteristic c = s.getCharacteristic(LEVEL);
            if (!BATTERY.equals(s.getUuid()) || c == null) return "service or characteristic lost";
            if (c.getProperties() != (BluetoothGattCharacteristic.PROPERTY_READ
                    | BluetoothGattCharacteristic.PROPERTY_NOTIFY)) {
                return "properties " + c.getProperties();
            }
            if (c.getDescriptor(CCC) == null) return "descriptor lost";
            return null;
        } finally {
            p.recycle();
        }
    }

    // Flags, a 16-bit service UUID, a name, transmit power, manufacturer data, then a
    // structure that claims more bytes than there are.
    static final byte[] ADVERTISEMENT = {
        2, 0x01, 0x06,
        3, 0x03, 0x0F, 0x18,
        4, 0x09, 'a', '4', 'l',
        2, 0x0A, (byte) -4,
        5, (byte) 0xFF, (byte) 0xD5, 0x06, 1, 2,
        9, 0x16, 0x0F};

    static ScanRecord record() throws Exception {
        return (ScanRecord) ScanRecord.class.getMethod("parseFromBytes", byte[].class)
                .invoke(null, (Object) ADVERTISEMENT);
    }

    static String scanRecord() throws Exception {
        ScanRecord r = record();
        if (r.getAdvertiseFlags() != 6) return "flags " + r.getAdvertiseFlags();
        if (r.getServiceUuids() == null || r.getServiceUuids().size() != 1
                || !BATTERY.equals(r.getServiceUuids().get(0).getUuid())) {
            return "service UUIDs " + r.getServiceUuids();
        }
        if (!"a4l".equals(r.getDeviceName())) return "name " + r.getDeviceName();
        if (r.getTxPowerLevel() != -4) return "tx power " + r.getTxPowerLevel();
        byte[] m = r.getManufacturerSpecificData(0x06D5);
        if (m == null || m.length != 2 || m[0] != 1 || m[1] != 2) return "manufacturer data";
        if (!r.getServiceData().isEmpty()) return "the truncated structure was read";
        return null;
    }

    static String scanFilter(BluetoothDevice device) throws Exception {
        ScanResult result = new ScanResult(device, record(), -60, 1L);
        ScanFilter battery =
                new ScanFilter.Builder().setServiceUuid(new ParcelUuid(BATTERY)).build();
        ScanFilter level = new ScanFilter.Builder().setServiceUuid(new ParcelUuid(LEVEL)).build();
        ScanFilter maker = new ScanFilter.Builder()
                .setManufacturerData(0x06D5, new byte[] {1, 9}, new byte[] {(byte) 0xFF, 0})
                .build();
        ScanFilter other = new ScanFilter.Builder().setDeviceAddress("11:22:33:44:55:66").build();
        if (!battery.matches(result)) return "its service UUID did not match";
        if (level.matches(result)) return "another service UUID matched";
        if (!maker.matches(result)) return "masked manufacturer data did not match";
        if (other.matches(result)) return "another address matched";
        if (result.getRssi() != -60 || !result.isConnectable()) return "result fields";
        return null;
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        final BluetoothManager manager = (BluetoothManager) getSystemService("bluetooth");
        final BluetoothAdapter adapter = manager != null ? manager.getAdapter() : null;
        if (adapter == null) {
            Log.i("acl", "BTLE: adapter FAIL none");
            Log.i("acl", "BTLE: done");
            return;
        }
        final BluetoothDevice device = adapter.getRemoteDevice("AA:BB:CC:DD:EE:FF");
        for (String name : new String[] {"model", "parcel", "scan-record", "scan-filter"}) {
            String problem;
            try {
                problem = name.equals("model") ? model() : name.equals("parcel") ? parcel()
                        : name.equals("scan-record") ? scanRecord() : scanFilter(device);
            } catch (Throwable t) {
                problem = t.toString();
            }
            report(name, problem);
        }

        // No device is in reach: the callback is told the connection failed.
        BluetoothGatt gatt = device.connectGatt(this, false, new BluetoothGattCallback() {
            @Override public void onConnectionStateChange(BluetoothGatt g, int status,
                    int newState) {
                report("connect", status != BluetoothGatt.GATT_SUCCESS
                        && newState == BluetoothProfile.STATE_DISCONNECTED && g.getDevice() != null
                        ? null : "status " + status + " state " + newState);
            }
        });
        if (gatt == null) report("connect", "connectGatt returned null");
        else if (gatt.discoverServices()) report("discover", "started with no connection");
        else report("discover", null);

        // The advertiser of a4l's own class, whatever the adapter's state.
        try {
            Object advertiser = Class.forName("android.bluetooth.le.BluetoothLeAdvertiser")
                    .getConstructor().newInstance();
            advertiser.getClass().getMethod("startAdvertising", AdvertiseSettings.class,
                    AdvertiseData.class, AdvertiseCallback.class).invoke(advertiser,
                    new AdvertiseSettings.Builder().setConnectable(true).build(),
                    new AdvertiseData.Builder().addServiceUuid(new ParcelUuid(BATTERY)).build(),
                    new AdvertiseCallback() {
                        @Override public void onStartSuccess(AdvertiseSettings s) {
                            report("advertise", "reported started");
                        }
                        @Override public void onStartFailure(int errorCode) {
                            report("advertise", errorCode
                                    == AdvertiseCallback.ADVERTISE_FAILED_FEATURE_UNSUPPORTED
                                    ? null : "error " + errorCode);
                        }
                    });
        } catch (Throwable t) {
            report("advertise", t.toString());
        }

        BluetoothGattServer server =
                manager.openGattServer(this, new BluetoothGattServerCallback() {});
        report("server", server == null ? "null" : server.addService(service())
                ? "took a service with no daemon to serve it" : null);

        new Handler(getMainLooper()).postDelayed(new Runnable() {
            @Override public void run() { Log.i("acl", "BTLE: done"); }
        }, 1500);
    }
}
