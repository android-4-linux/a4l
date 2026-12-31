// SPDX-License-Identifier: Apache-2.0
// Provenance: Android android.bluetooth.BluetoothAdapter/BluetoothDevice public
// surface (AOSP android.jar api-33 stubs, Apache-2.0); host mapping from BlueZ
// (org.bluez Adapter1/Device1) D-Bus API docs; sdbus-c++ + cached-object-model
// pattern after jwinarske/sdbus-cpp-examples/src/bluez and
// jwinarske/bluez_native (both Apache-2.0). No GPL-3.0 sources. See
// docs/bluetooth-scope.md.
//
// svc/bluetooth translates the host Bluetooth daemon (BlueZ) into the slice of
// BluetoothAdapter/BluetoothDevice state Android apps read. The backend
// snapshots the BlueZ object tree once (GetManagedObjects) and keeps a small
// in-memory model live from PropertiesChanged / InterfacesAdded /
// InterfacesRemoved, so the (synchronous) Android getters answer off the cache
// with no D-Bus round-trip; the Java shims + the JNI seam speak only
// AndroidBtState.
#ifndef ACL_SVC_BLUETOOTH_BT_BACKEND_H
#define ACL_SVC_BLUETOOTH_BT_BACKEND_H

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace acl::bt {

// BluetoothAdapter.STATE_* (android.bluetooth.BluetoothAdapter).
enum : int {
  kStateOff = 10,
  kStateTurningOn = 11,
  kStateOn = 12,
  kStateTurningOff = 13
};
// BluetoothDevice.BOND_* .
enum : int { kBondNone = 10, kBondBonding = 11, kBondBonded = 12 };

// One remote device (a BlueZ Device1), reduced to the
// android.bluetooth.BluetoothDevice slice.
struct BtDevice {
  std::string address;         // AA:BB:CC:DD:EE:FF (BluetoothDevice.getAddress)
  std::string name;            // Alias/Name (getName)
  std::string path;            // BlueZ object path (for Connect/Disconnect)
  int cls = 0;                 // Class (u) → BluetoothClass
  int bond_state = kBondNone;  // Paired → BOND_BONDED
  bool connected = false;      // Device1.Connected
  bool a2dp =
      false;  // advertises an A2DP UUID (sink/source) → a BluetoothA2dp device
};

// The Android-visible adapter truth, independent of the host daemon.
struct AndroidBtState {
  bool present = false;      // an adapter exists at all
  int state = kStateOff;     // STATE_ON when Powered, else STATE_OFF
  std::string address;       // getAddress()
  std::string name;          // getName() (Alias)
  bool discovering = false;  // isDiscovering()
  std::vector<BtDevice>
      devices;  // all known devices; getBondedDevices() filters bond_state
};

// One LE advertisement, as BlueZ reports a device while it scans. BlueZ gives
// the fields, not the bytes on the air.
struct LeAdvert {
  std::string address;
  std::string name;  // empty if the device sent none
  int rssi = 0;
  int tx_power = 127;  // 127: not present (ScanResult.TX_POWER_NOT_PRESENT)
  bool random_address = false;
  std::vector<std::string> uuids;  // service UUIDs, 128-bit strings
  std::vector<std::pair<std::uint16_t, std::vector<std::uint8_t>>> manufacturer;
  std::vector<std::pair<std::string, std::vector<std::uint8_t>>> service_data;
  int flags = -1;       // the Flags field (AD type 0x01), or -1 if not reported
  int appearance = -1;  // the Appearance field (0x19), or -1
  // Fields BlueZ passes on unparsed (Device1.AdvertisingData, which a daemon
  // offers in its experimental mode): AD type and data.
  std::vector<std::pair<std::uint8_t, std::vector<std::uint8_t>>> other;
};

// One attribute of a connected device's GATT database: a BlueZ GattService1,
// GattCharacteristic1 or GattDescriptor1 object. `path` names it in the calls
// below; `parent` is the path of the service or characteristic it is in.
struct GattAttribute {
  enum Kind { kService = 0, kCharacteristic = 1, kDescriptor = 2 };
  int kind = kService;
  std::string path;
  std::string parent;
  std::string uuid;
  bool primary = true;  // services
  int properties =
      0;  // characteristics: BluetoothGattCharacteristic.PROPERTY_*
};

// One step of a pairing that wants an answer or shows something: a call BlueZ
// made on a4l's pairing agent (org.bluez.Agent1).
struct PairingRequest {
  enum Kind {
    kConfirm = 0,       // both sides show `passkey`: is it the same? (yes/no)
    kEnterPasskey = 1,  // type the 6-digit number the device shows
    kEnterPin = 2,      // type the device's PIN (legacy pairing)
    kShowPasskey = 3,   // type `passkey` on the device; nothing to answer
    kShowPin = 4,       // type `pin` on the device; nothing to answer
    kConsent = 5,       // pair with this device? (yes/no)
  };
  long id = 0;  // names the request in pairing_answer
  std::string address;
  int kind = kConsent;
  std::uint32_t passkey = 0;
  std::string pin;
};

// What to advertise (android.bluetooth.le.AdvertiseSettings and AdvertiseData,
// the advertisement and the scan response taken together: BlueZ decides which
// of the two a field goes in).
struct LeAdvertisement {
  bool connectable = true;
  int timeout_s = 0;  // 0: until stopped
  bool include_name = false;
  bool include_tx_power = false;
  std::vector<std::string> uuids;
  std::vector<std::string> solicit_uuids;
  std::vector<std::pair<std::uint16_t, std::vector<std::uint8_t>>> manufacturer;
  std::vector<std::pair<std::string, std::vector<std::uint8_t>>> service_data;
};

// One GATT service an app serves, with its characteristics and descriptors in
// one list. `index` names an attribute in the events and calls below; a
// descriptor's `parent` is its characteristic's index.
struct ServerAttribute {
  bool descriptor = false;
  int index = 0;
  int parent = -1;
  std::string uuid;
  int properties = 0;   // BluetoothGattCharacteristic.PROPERTY_*
  int permissions = 0;  // BluetoothGattCharacteristic/Descriptor.PERMISSION_*
};
struct ServerService {
  std::string uuid;
  bool primary = true;
  std::vector<ServerAttribute> attributes;
};

// A remote device's read or write of an attribute an app serves.
struct ServerRequest {
  long id = 0;  // names the request in server_respond; 0: no answer wanted
  long service = 0;
  int index = 0;
  bool write = false;
  std::string address;  // empty if BlueZ did not say which device
  int offset = 0;
  int mtu = 0;                      // 0 if BlueZ did not say
  std::vector<std::uint8_t> value;  // a write's
};

// What the backend reports for LE, each on its D-Bus event-loop thread.
// `status` is a BluetoothGatt.GATT_* value; `request` is what the caller passed
// in.
struct LeEvents {
  std::function<void(const LeAdvert&)> advert;
  // A device's link changed, or a connect asked for it: connected, and
  // whether BlueZ has its GATT database (ServicesResolved). `reason` is why a
  // link went, as the status Android gives BluetoothGattCallback (the HCI
  // reason: 8 timeout, 19 the remote end, 22 this host, 5 authentication), or
  // 0 where the daemon did not say (BlueZ before Device1.Disconnected).
  std::function<void(const std::string& address,
                     bool connected,
                     bool resolved,
                     int reason)>
      link;
  std::function<void(const std::string& address)> connect_failed;
  std::function<
      void(long request, int status, const std::vector<std::uint8_t>&)>
      read;
  std::function<void(long request, int status)> written;
  // A notification or indication for a characteristic that has them on.
  std::function<void(const std::string& path, const std::vector<std::uint8_t>&)>
      changed;
  // Pairing: a step for the user, BlueZ withdrawing every step still open
  // (it gave up, or the device did), and how a pairing a4l started ended.
  std::function<void(const PairingRequest&)> pairing;
  std::function<void()> pairing_cancelled;
  std::function<void(const std::string& address, bool bonded)> bond_done;
  // Peripheral role. How an advertise_start ended (an
  // AdvertiseCallback.ADVERTISE_FAILED_* value, 0 for started), how a
  // server_add ended, a remote device's request, and a remote device turning
  // a characteristic's notifications on or off.
  std::function<void(long id, int error)> advertising;
  std::function<void(long service, bool ok)> server_added;
  std::function<void(const ServerRequest&)> server_request;
  std::function<void(long service, int index, bool enable)> server_subscribed;
};

// A backend owns a D-Bus proxy to the host Bluetooth daemon. snapshot() answers
// the synchronous reads off the cache; the mutators call the daemon; set_sink()
// arms an async callback fired on every relevant change (→ ACTION_* broadcasts
// in L1).
class IBtBackend {
 public:
  virtual ~IBtBackend() = default;

  virtual const char* name() const noexcept = 0;
  virtual AndroidBtState snapshot() const = 0;
  // Reads the devices again where a change to one may have gone unheard: a
  // backend hears only of the devices the process has to do with. Makes a
  // call to the daemon.
  virtual void refresh() {}

  virtual bool set_powered(bool on) = 0;
  // Powers the adapter for a user who asked for it, with the radio's soft block
  // lifted if BlueZ refuses at first, and waits until it is on: some seconds at
  // most.
  virtual bool turn_on() { return false; }
  virtual bool start_discovery() = 0;
  virtual bool stop_discovery() = 0;

  // Connect/disconnect a device by address (BlueZ Device1.Connect/Disconnect) —
  // the A2DP profile's connect(device)/disconnect(device).
  virtual bool connect_device(const std::string& address) = 0;
  virtual bool disconnect_device(const std::string& address) = 0;

  virtual void set_sink(
      std::function<void(const AndroidBtState&)> on_change) = 0;

  // ── LE scan and GATT client. A backend without them answers false. ──
  virtual void set_le_events(LeEvents) {}
  // Scan for LE advertisements (Adapter1 discovery with an LE filter); each
  // device seen is reported through LeEvents::advert until le_scan_stop.
  virtual bool le_scan_start() { return false; }
  virtual bool le_scan_stop() { return false; }
  // Connect to a device BlueZ knows (Device1.Connect). False if it knows none
  // at that address. The outcome arrives as LeEvents::link or connect_failed.
  virtual bool gatt_connect(const std::string& /*address*/) { return false; }
  virtual bool gatt_disconnect(const std::string& /*address*/) { return false; }
  // The device's GATT database, once resolved: services, then characteristics,
  // then descriptors.
  virtual std::vector<GattAttribute> gatt_attributes(
      const std::string& /*address*/) {
    return {};
  }
  // Read or write a characteristic or descriptor by path; the outcome arrives
  // as LeEvents::read or written with `request`. False if not started.
  virtual bool gatt_read(const std::string& /*path*/,
                         bool /*descriptor*/,
                         long /*request*/) {
    return false;
  }
  // `type`: how to write a characteristic (ignored for a descriptor).
  enum WriteType { kWriteCommand = 0, kWriteRequest = 1, kWriteReliable = 2 };
  virtual bool gatt_write(const std::string& /*path*/,
                          bool /*descriptor*/,
                          const std::vector<std::uint8_t>& /*value*/,
                          int /*type*/,
                          long /*request*/) {
    return false;
  }
  // Turn a characteristic's notifications on or off (StartNotify/StopNotify,
  // which write its client configuration). The outcome arrives as
  // LeEvents::written when `request` is not 0.
  virtual bool gatt_notify(const std::string& /*path*/,
                           bool /*enable*/,
                           long /*request*/) {
    return false;
  }
  // Pair with a device BlueZ knows (Device1.Pair), with a4l as the agent that
  // is asked to confirm. False if not started. The steps arrive as
  // LeEvents::pairing and the outcome as bond_done.
  virtual bool pair(const std::string& /*address*/) { return false; }
  virtual bool cancel_pairing(const std::string& /*address*/) { return false; }
  // The user's answer to a PairingRequest: yes or no, and for the two kinds
  // that ask for one, the passkey or PIN typed.
  virtual void pairing_answer(long /*id*/,
                              bool /*accept*/,
                              const std::string& /*text*/) {}
  // ── Peripheral role: advertising and a GATT server. ──
  // Advertise (LEAdvertisingManager1.RegisterAdvertisement, with an object a4l
  // serves for BlueZ to read the data from). The outcome arrives as
  // LeEvents::advertising. False if not started.
  virtual bool advertise_start(long /*id*/, const LeAdvertisement&) {
    return false;
  }
  virtual bool advertise_stop(long /*id*/) { return false; }
  // Serve a GATT service (GattManager1.RegisterApplication, with a tree of
  // objects a4l serves). The outcome arrives as LeEvents::server_added, and
  // remote devices' requests as server_request and server_subscribed.
  virtual bool server_add(long /*service*/, const ServerService&) {
    return false;
  }
  virtual bool server_remove(long /*service*/) { return false; }
  // Answer a ServerRequest: a BluetoothGatt.GATT_* status and, for a read, the
  // value.
  virtual void server_respond(long /*request*/,
                              int /*status*/,
                              const std::vector<std::uint8_t>& /*value*/) {}
  // Notify or indicate a characteristic's new value to the devices that
  // turned its notifications on. False if it is not served.
  virtual bool server_notify(long /*service*/,
                             int /*index*/,
                             const std::vector<std::uint8_t>& /*value*/) {
    return false;
  }
  // The link's ATT MTU as BlueZ negotiated it, or 0 if not known.
  virtual int gatt_mtu(const std::string& /*address*/) { return 0; }
  // The device's last RSSI, or 127 if BlueZ has none.
  virtual int device_rssi(const std::string& /*address*/) { return 127; }
  // Android's BluetoothDevice type: 0 unknown, 1 classic, 2 LE, 3 dual.
  virtual int device_type(const std::string& /*address*/) { return 0; }
  // The service UUIDs BlueZ holds for the device (its UUIDs property), into
  // `out`. False where the daemon does not know the device or has no UUIDs for
  // it, which Android answers with null.
  virtual bool device_uuids(const std::string& /*address*/,
                            std::vector<std::string>* /*out*/) {
    return false;
  }
};

// Probe the system bus and construct the backend that owns it: BlueZ when
// present (ACL_BT_BACKEND env override honored), else a Null backend (no
// adapter). Never null.
std::unique_ptr<IBtBackend> make_bt_backend();

}  // namespace acl::bt

#endif  // ACL_SVC_BLUETOOTH_BT_BACKEND_H
