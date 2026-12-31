<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Provenance: Android android.bluetooth.* public surface (AOSP android.jar api-33 stubs,
     Apache-2.0); host mapping from BlueZ (org.bluez) D-Bus API docs; sdbus-c++ usage +
     cached-object-model patterns after jwinarske/sdbus-cpp-examples/src/bluez and
     jwinarske/bluez_native (both Apache-2.0). No GPL-3.0 sources. -->

# android.bluetooth → BlueZ mapping — scope

## Problem

`android.bluetooth.BluetoothAdapter` is a **ClassNotFoundException** under host ART: unlike
`android.net.*` (which we vendor/shim), the bluetooth classes moved to a mainline module and are
absent from the `framework-minus-apex` boot classpath. a2dp.Vol (a Bluetooth A2DP volume app) dies
at `BluetoothAdapter.getDefaultAdapter()` during onCreate. So bluetooth needs **two** pieces, exactly
like connectivity did (`android.net.*` cluster + `svc/net`):

1. a clean-room **`android.bluetooth.*` cluster on the boot classpath**, and
2. a host backend, **`svc/bluetooth`**, translating BlueZ (`org.bluez`) D-Bus into it.

BlueZ is present and testable on desktop/device: this host runs `bluetoothd` with a real adapter
`/org/bluez/hci0` (`Powered=true`, `Address`, `Name`, `Discovering`, `StartDiscovery`/`StopDiscovery`).

## Architecture (mirror svc/net + android.net.*)

```
app → android.bluetooth.BluetoothAdapter (clean-room, boot classpath)
        │  native seam (BluetoothBridge / nGetAdapterState, nGetBondedDevices, …)
        ▼
     svc/bluetooth  (sdbus-c++)  ──►  org.bluez  (system bus)
        AndroidBtState ◄── Adapter1 / Device1 / (Media*) via ObjectManager
```

- `svc/bluetooth/bt_backend.{h,cpp}`: an `IBtBackend` + a **BlueZ** backend and a **Null** backend
  (adapter absent → `STATE_OFF`, empty bonded set), `make_bt_backend()` probing
  `NameHasOwner("org.bluez")` — the exact svc/net shape.
- **Cached object model (bluez_native pattern), not getProperty-per-call.** Unlike svc/net (one
  daemon, cheap reads), bluetooth is multi-device and the Android getters are synchronous, so the
  BlueZ backend snapshots the tree once via `GetManagedObjects` on connect into a small in-memory
  model (one adapter record + a device map keyed by object path / address), then keeps it live from
  `PropertiesChanged` (per object) + `InterfacesAdded`/`InterfacesRemoved` (device appear/disappear).
  Android reads (`isEnabled`, `getBondedDevices`, `isDiscovering`, device props) answer off the
  cache with no D-Bus round-trip; only mutations (`enable`, `startDiscovery`, `connect`) call BlueZ.
  The async event loop runs on the backend's own connection (`enterEventLoopAsync`), like svc/net.
- `svc/bluetooth/bt_jni.{h,cpp}`: `register_bt_natives(env)` binds the clean-room
  `org.acl.internal.BluetoothBridge` (or the shim classes' natives) to the backend.
- Clean-room `android.bluetooth.{BluetoothAdapter,BluetoothDevice,BluetoothManager,BluetoothClass,
  BluetoothProfile}` on the boot classpath (safe: real classes are apex-absent from `$BOOT`).
  `BluetoothManager` is a `getSystemService("bluetooth")` Manager, so it also wires through
  `AppContext.getSystemService` (like connectivity/notification).

## sdbus-c++ / BlueZ patterns (from sdbus-cpp-examples/src/bluez)

- `bluez_client.{h,cc}`: enumerate adapters + devices via **ObjectManager**
  (`org.freedesktop.DBus.ObjectManager.GetManagedObjects` on `/`), filtering by the
  `org.bluez.Adapter1` / `org.bluez.Device1` interface in each object's dict.
- Per-interface proxy headers (`adapter1.h`, `device1.h`, `battery1.h`, `media1.h`, `input1.h`,
  `gatt_*`): the same `createProxy` + `getProperty(...).onInterface(...)` + `callMethod(...)` +
  `uponSignal("PropertiesChanged")` shape svc/net already uses.
- `InterfacesAdded` / `InterfacesRemoved` (ObjectManager) + per-device `PropertiesChanged` drive the
  change sink → Android broadcasts (`ACTION_STATE_CHANGED`, `ACTION_DISCOVERY_*`, `ACTION_FOUND`).

## Mapping table (BlueZ → android.bluetooth)

| Android (BluetoothAdapter)            | BlueZ `org.bluez.Adapter1` on `/org/bluez/hciN`             |
|---------------------------------------|-------------------------------------------------------------|
| `getState()` / `isEnabled()`          | `Powered` (true → `STATE_ON`, false → `STATE_OFF`)          |
| `enable()` / `disable()`              | set `Powered` = true/false (writable)                        |
| `ACTION_REQUEST_ENABLE`               | the desktop's permission dialog, each time; on a yes `Powered` = true, with the radio's rfkill block lifted if BlueZ refuses |
| `getAddress()`                        | `Address` ("8C:B8:7E:…")                                     |
| `getName()` / `setName()`             | `Alias` (writable; `Name` is read-only)                     |
| `isDiscovering()`                     | `Discovering`                                               |
| `startDiscovery()` / `cancelDiscovery()` | `StartDiscovery()` / `StopDiscovery()`                   |
| `getScanMode()` / discoverable        | `Discoverable` + `DiscoverableTimeout`                       |
| `getBondedDevices()`                  | ObjectManager → each `Device1` with `Paired=true`           |
| `getRemoteDevice(addr)`               | construct `BluetoothDevice` for `/org/bluez/hciN/dev_AA_…`  |

| Android (BluetoothDevice)             | BlueZ `org.bluez.Device1`                                    |
|---------------------------------------|-------------------------------------------------------------|
| `getAddress()` / `getName()`          | `Address` / `Alias`(or `Name`)                              |
| `getBondState()`                      | `Paired`/`Bonded`                                           |
| `getBluetoothClass()`                 | `Class` (u) → `BluetoothClass`                              |
| connection                            | `Connected`                                                 |
| `getUuids()`                          | `UUIDs` (null where the daemon has none)                    |
| `fetchUuidsWithSdp()`                 | `ACTION_UUID` with `UUIDs` as held: no call starts SDP      |
| `createBond()` / `connect()`          | `Pair()` / `Connect()`                                      |

## a2dp.Vol specifics (the harder half)

a2dp.Vol reads the adapter (`getDefaultAdapter`/`isEnabled`/`getBondedDevices`/`getRemoteDevice`/
`getBluetoothClass`) **and** drives the **A2DP profile** via `android.bluetooth.IBluetoothA2dp`
(`getProfileProxy(A2DP)` → `BluetoothA2dp.connect`). That profile path is a **Binder** interface
(`IBluetoothA2dp$Stub$Proxy`) — no Binder (ADR-3). Map it at the Manager boundary instead: a
clean-room `BluetoothA2dp` whose `connect(device)`/`getConnectionState`/`getConnectedDevices` route
to `svc/bluetooth` → BlueZ `Device1.Connect()` (A2DP is a BlueZ-side profile) + `MediaControl1`/
`MediaTransport1` state, **not** a real `IBluetoothA2dp`. `getProfileProxy` returns our shim and
fires the `ServiceListener` immediately.

## Phasing

- **P1 — adapter read (unblocks a2dp.Vol onCreate):** clean-room `BluetoothAdapter`/`BluetoothManager`
  + `svc/bluetooth` BlueZ Adapter1 read: `getDefaultAdapter`/`isEnabled`/`getState`/`getAddress`/
  `getName`, `getBondedDevices` (Device1 Paired), `getRemoteDevice`, `checkBluetoothAddress`. Read-only.
- **P2 — discovery + device details + broadcasts:** `startDiscovery`/`cancelDiscovery`/`isDiscovering`,
  `BluetoothDevice` props + `BluetoothClass`, and the `ACTION_*` broadcasts (via the existing
  registerReceiver sticky/deliver seam) from `PropertiesChanged`/`InterfacesAdded`.
- **P3 — A2DP profile:** clean-room `BluetoothA2dp`/`BluetoothProfile` → BlueZ `Device1.Connect` +
  `Media*`. Enough for a2dp.Vol to connect/observe A2DP sinks. (RFCOMM sockets are out of scope
  until an app needs them.)
- **P4 — LE and GATT classes:** the classes an LE app links against, so that it starts:
  `BluetoothGatt`, `BluetoothGattCallback`, `BluetoothGattService` / `Characteristic` /
  `Descriptor`, `BluetoothGattServer` and its callback, `BluetoothStatusCodes`, and in
  `android.bluetooth.le` the advertiser, `AdvertiseData`, `AdvertiseSettings`, `ScanRecord`,
  and full `ScanResult`, `ScanFilter` and `ScanSettings`. Sensirion MyAmbience needed these to
  start. With no daemon each call says so the way Android does when it cannot do the thing.
- **P5 — LE scan and GATT client over BlueZ:**
  - *Scan:* `BluetoothLeScanner` (and the old `startLeScan`) run an `Adapter1` discovery with
    `SetDiscoveryFilter {Transport: le, DuplicateData: true}`. Each `Device1` that appears or
    whose `RSSI`, `ManufacturerData` or `ServiceData` changes is one scan result. BlueZ gives
    the fields of an advertisement and not its bytes, so the bytes of `ScanRecord` are written
    out again from the fields: `AdvertisingFlags`, `UUIDs`, `Name`, `TxPower`, `Appearance`,
    `ServiceData`, `ManufacturerData`, and what `AdvertisingData` holds where the daemon has
    it (its experimental mode). The order of the fields is not the device's.
    Filters are matched in a4l, and so is what the settings ask of the reporting: a report
    delay batches results, `CALLBACK_TYPE_FIRST_MATCH` and `MATCH_LOST` follow which devices
    are in reach (lost after 5 s unheard, 10 s in the sticky match mode), and an
    opportunistic scan starts none and hears the others'. The scan mode's duty cycle, the
    PHY and the number of matches are the daemon's and the controller's.
  - *GATT client:* `connectGatt` is `Device1.Connect`; the link's state follows `Connected`
    and `ServicesResolved`. BlueZ discovers services itself, and `discoverServices` reports
    its `GattService1` / `GattCharacteristic1` / `GattDescriptor1` objects once resolved.
    Reads and writes are `ReadValue` / `WriteValue` (`type` request or command).
    A link that goes reports why in `onConnectionStateChange`, as Android does: success
    after `disconnect()`, else the reason of `Device1.Disconnected` (8 timeout, 19 the
    remote end, 22 this host, 5 authentication), or `GATT_ERROR` (133) from a BlueZ that
    does not send that signal.
    Notifications: BlueZ hides the client configuration descriptor (0x2902) and writes it
    itself in `StartNotify` / `StopNotify`, so a4l puts one in each characteristic that
    notifies or indicates and maps a write to it onto those calls; a changed `Value` of a
    characteristic with notifications on is `onCharacteristicChanged`. The MTU is the
    characteristic's `MTU` property. A reliable-write transaction is held in a4l and sent
    at `executeReliableWrite`, each write as `WriteValue` with `type: reliable` (BlueZ runs
    prepare and execute itself, one characteristic to a call, so the transaction is not
    atomic across characteristics). BlueZ has no call for the PHY or the connection
    parameters: the PHY calls answer `GATT_REQUEST_NOT_SUPPORTED`, and a connection priority
    is accepted and not applied.
  - A device has to be one BlueZ knows (seen in a scan, or paired) to be connected to.
- **P6 — bonding:** `BluetoothDevice.createBond` is `Device1.Pair`, with a4l registered as
  BlueZ's pairing agent (`org.bluez.Agent1`, capability `KeyboardDisplay`) for this
  connection's own pairings; it is not made the machine's default agent. The steps that are
  the user's — confirm a passkey, type a passkey or PIN, read one out, consent — are asked in
  a dialog a4l shows over the app's top Activity, as Android asks in the system's. The dialog
  is in the app's process, as all of a4l is: it is there for a person to see and confirm, and
  is no barrier to an app that sets out to answer it. `ACL_BT_PAIRING=accept` or `=reject`
  answers the yes-or-no steps with no dialog, for a machine with nobody at it and for tests;
  steps that need typing are refused under it. The outcome is `ACTION_BOND_STATE_CHANGED`
  (none, bonding, then bonded or none). Not offered: `removeBond`, and the app answering a
  pairing itself (`setPin`, `setPairingConfirmation`, `ACTION_PAIRING_REQUEST`).

- **P7 — peripheral role:** a4l serves objects on the bus for BlueZ to read and call, as
  it does for MPRIS.
  - *Advertising:* `BluetoothLeAdvertiser.startAdvertising` exports an `LEAdvertisement1`
    object (`Type` peripheral or broadcast, `ServiceUUIDs`, `SolicitUUIDs`,
    `ManufacturerData`, `ServiceData`, `Includes` local-name and tx-power, `Timeout`, and
    `Discoverable` on a connectable one, which a scanner needs to list it) and registers it
    with `LEAdvertisingManager1`. The advertisement and the scan response go
    to BlueZ as one set of fields; it builds the packets. The mode and the power level are
    its own. BlueZ's error becomes an `ADVERTISE_FAILED_*` code. Advertising sets are not
    offered.
  - *GATT server:* each `addService` is one application (`GattManager1.RegisterApplication`):
    a root with an object manager, a `GattService1`, and a `GattCharacteristic1` or
    `GattDescriptor1` for each attribute, with `Flags` from Android's properties and
    permissions. BlueZ's `ReadValue` and `WriteValue` become `onCharacteristicReadRequest`
    and the like, answered by `sendResponse` (a `GATT_*` status becomes a BlueZ error); a
    write command wants no answer. `notifyCharacteristicChanged` changes the
    characteristic's `Value`, which BlueZ sends to the devices that asked. BlueZ keeps the
    client configuration descriptor (0x2902) itself: one the app adds is not exported, and
    `StartNotify` / `StopNotify` reach the app as a write to it that wants no answer. BlueZ
    does not say which device that was, nor always which made a request: those are reported
    for the device that connected last. Prepared writes arrive assembled, as one write.

## Scope / risk

Roughly svc/net-sized for P1 (one backend + Adapter1 reads + 5 clean-room classes), plus the
`android.bluetooth.*` boot-classpath cluster (bigger than `android.net.*` — Adapter/Device/Manager/
Class/Profile). P2/P3 add device enumeration and the profile shim. The A2DP profile is the only real
unknown (BlueZ exposes A2DP as a device profile + `Media*`, not a 1:1 of `IBluetoothA2dp`); everything
else is a direct property/method map. License: BlueZ is a **reference** (its D-Bus API docs), not
linked; sdbus-c++ stays LGPL-2.1 dynamic (policy-OK). No GPL-3.0 sources.
