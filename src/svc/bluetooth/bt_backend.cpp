// SPDX-License-Identifier: Apache-2.0
// Provenance: BlueZ org.bluez Adapter1/Device1/GattService1/
// GattCharacteristic1/GattDescriptor1 + org.freedesktop.DBus.ObjectManager
// D-Bus API docs (doc/org.bluez.*.rst) →
// android.bluetooth.BluetoothAdapter/BluetoothDevice (AOSP android.jar stubs,
// Apache-2.0). sdbus-c++ + cached-object-model pattern after
// jwinarske/sdbus-cpp-examples/src/bluez and jwinarske/bluez_native
// (Apache-2.0). No GPL-3.0 sources.
#include "svc/bluetooth/bt_backend.h"

#include "acl_config.h"
#include "log/log.h"
#include "log/shutdown.h"
#include "svc/bluetooth/rfkill.h"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#if ACL_HAVE_SDBUS
#include <sdbus-c++/sdbus-c++.h>
#endif

namespace acl::bt {
namespace {

constexpr std::string_view kTag = "svc.bluetooth";

// The Null backend: no BlueZ (or no sdbus). No adapter → STATE_OFF, empty
// bonded set.
class NullBackend : public IBtBackend {
 public:
  const char* name() const noexcept override { return "null"; }
  AndroidBtState snapshot() const override { return {}; }
  bool set_powered(bool) override { return false; }
  bool start_discovery() override { return false; }
  bool stop_discovery() override { return false; }
  bool connect_device(const std::string&) override { return false; }
  bool disconnect_device(const std::string&) override { return false; }
  void set_sink(std::function<void(const AndroidBtState&)>) override {}
};

#if ACL_HAVE_SDBUS

using PropMap = std::map<std::string, sdbus::Variant>;
using IfaceMap = std::map<std::string, PropMap>;
using ManagedObjects = std::map<sdbus::ObjectPath, IfaceMap>;

bool get_bool(const PropMap& p, const char* k) {
  auto it = p.find(k);
  if (it == p.end())
    return false;
  try {
    return it->second.get<bool>();
  } catch (...) {
    return false;
  }
}
std::string get_str(const PropMap& p, const char* k) {
  auto it = p.find(k);
  if (it == p.end())
    return {};
  try {
    return it->second.get<std::string>();
  } catch (...) {
    return {};
  }
}
std::uint32_t get_u32(const PropMap& p, const char* k) {
  auto it = p.find(k);
  if (it == p.end())
    return 0;
  try {
    return it->second.get<std::uint32_t>();
  } catch (...) {
    return 0;
  }
}
// True if the device's UUIDs advertise an A2DP profile (sink 0000110b / source
// 0000110a).
bool has_a2dp(const PropMap& p) {
  auto it = p.find("UUIDs");
  if (it == p.end())
    return false;
  try {
    for (const std::string& u : it->second.get<std::vector<std::string>>()) {
      if (u.size() >= 8 && (u.compare(0, 8, "0000110b") == 0 ||
                            u.compare(0, 8, "0000110a") == 0))
        return true;
    }
  } catch (...) {
  }
  return false;
}

constexpr const char* kDevice = "org.bluez.Device1";
constexpr const char* kService = "org.bluez.GattService1";
constexpr const char* kCharacteristic = "org.bluez.GattCharacteristic1";
constexpr const char* kDescriptor = "org.bluez.GattDescriptor1";
constexpr const char* kAgent = "org.bluez.Agent1";
// Where a4l's pairing agent is on the bus. A path of a4l's own choosing.
constexpr const char* kAgentPath = "/org/a4l/bluetooth/agent";

// BluetoothGatt.GATT_* for a BlueZ error (doc/org.bluez.GattCharacteristic.rst
// lists the names a call can fail with).
int gatt_status(const sdbus::Error& e, bool write) {
  const std::string n = e.getName();
  auto is = [&](const char* tail) { return n.find(tail) != std::string::npos; };
  if (is("NotPermitted"))
    return write ? 0x03 : 0x02;  // GATT_WRITE/READ_NOT_PERMITTED
  if (is("NotAuthorized"))
    return 0x08;  // GATT_INSUFFICIENT_AUTHORIZATION
  if (is("InvalidValueLength"))
    return 0x0d;  // GATT_INVALID_ATTRIBUTE_LENGTH
  if (is("InvalidOffset"))
    return 0x07;  // GATT_INVALID_OFFSET
  if (is("NotSupported"))
    return 0x06;  // GATT_REQUEST_NOT_SUPPORTED
  return 0x101;   // GATT_FAILURE
}

// An AdvertiseCallback.ADVERTISE_FAILED_* value for RegisterAdvertisement's
// error (doc/org.bluez.LEAdvertisingManager.rst).
int advertise_error(const sdbus::Error& e) {
  const std::string n = e.getName();
  auto is = [&](const char* tail) { return n.find(tail) != std::string::npos; };
  if (is("InvalidLength"))
    return 1;  // DATA_TOO_LARGE
  if (is("NotPermitted"))
    return 2;  // TOO_MANY_ADVERTISERS: the controller's instances are in use
  if (is("AlreadyExists"))
    return 3;  // ALREADY_STARTED
  if (is("NotSupported") || is("UnknownMethod") || is("UnknownObject") ||
      is("UnknownInterface"))
    return 5;  // FEATURE_UNSUPPORTED
  return 4;    // INTERNAL_ERROR
}

// The BlueZ error a server answers a request with, for a BluetoothGatt.GATT_*
// status that is not success.
sdbus::Error server_error(int status) {
  const char* name = "org.bluez.Error.Failed";
  switch (status) {
    case 0x02:
    case 0x03:
      name = "org.bluez.Error.NotPermitted";
      break;
    case 0x05:
    case 0x08:
    case 0x0f:
      name = "org.bluez.Error.NotAuthorized";
      break;
    case 0x06:
      name = "org.bluez.Error.NotSupported";
      break;
    case 0x07:
      name = "org.bluez.Error.InvalidOffset";
      break;
    case 0x0d:
      name = "org.bluez.Error.InvalidValueLength";
      break;
    default:
      break;
  }
  return sdbus::Error{sdbus::Error::Name{name}, "refused by the app"};
}

// The Flags of a characteristic or descriptor an app serves, from Android's
// properties and permissions.
std::vector<std::string> server_flags(const ServerAttribute& a) {
  std::vector<std::string> f;
  const int p = a.permissions;
  // PERMISSION_READ_ENCRYPTED 0x02, _MITM 0x04; WRITE_ENCRYPTED 0x20, _MITM
  // 0x40.
  const char* read = (p & 0x04) != 0   ? "encrypt-authenticated-read"
                     : (p & 0x02) != 0 ? "encrypt-read"
                                       : "read";
  const char* write = (p & 0x40) != 0   ? "encrypt-authenticated-write"
                      : (p & 0x20) != 0 ? "encrypt-write"
                                        : "write";
  if (a.descriptor) {
    if ((p & 0x07) != 0)
      f.emplace_back(read);
    if ((p & 0x70) != 0)
      f.emplace_back(write);
    return f;
  }
  if ((a.properties & 0x02) != 0)
    f.emplace_back(read);
  if ((a.properties & 0x04) != 0)
    f.emplace_back("write-without-response");
  if ((a.properties & 0x08) != 0)
    f.emplace_back(write);
  if ((a.properties & 0x10) != 0)
    f.emplace_back("notify");
  if ((a.properties & 0x20) != 0)
    f.emplace_back("indicate");
  if ((a.properties & 0x40) != 0)
    f.emplace_back("authenticated-signed-writes");
  return f;
}

// A GattCharacteristic1's Flags as BluetoothGattCharacteristic.PROPERTY_*.
int gatt_properties(const PropMap& p) {
  static const std::pair<const char*, int> kFlags[] = {
      {"broadcast", 0x01},
      {"read", 0x02},
      {"write-without-response", 0x04},
      {"write", 0x08},
      {"notify", 0x10},
      {"indicate", 0x20},
      {"authenticated-signed-writes", 0x40},
      {"extended-properties", 0x80},
  };
  int out = 0;
  auto it = p.find("Flags");
  if (it == p.end())
    return out;
  try {
    for (const std::string& f : it->second.get<std::vector<std::string>>())
      for (const auto& [name, bit] : kFlags)
        if (f == name)
          out |= bit;
  } catch (...) {
  }
  return out;
}

std::string get_path(const PropMap& p, const char* k) {
  auto it = p.find(k);
  if (it == p.end())
    return {};
  try {
    return it->second.get<sdbus::ObjectPath>();
  } catch (...) {
    return {};
  }
}

// A Device1's properties as an advertisement, if it has been heard (BlueZ
// keeps RSSI only for a device in range of a running discovery).
std::optional<LeAdvert> advert_of(const PropMap& p) {
  auto rssi = p.find("RSSI");
  if (rssi == p.end())
    return std::nullopt;
  LeAdvert a;
  try {
    a.rssi = rssi->second.get<std::int16_t>();
    a.address = get_str(p, "Address");
    a.name = get_str(p, "Name");
    a.random_address = get_str(p, "AddressType") == "random";
    if (auto it = p.find("TxPower"); it != p.end())
      a.tx_power = it->second.get<std::int16_t>();
    if (auto it = p.find("UUIDs"); it != p.end())
      a.uuids = it->second.get<std::vector<std::string>>();
    if (auto it = p.find("ManufacturerData"); it != p.end())
      for (const auto& [id, v] :
           it->second.get<std::map<std::uint16_t, sdbus::Variant>>())
        a.manufacturer.emplace_back(id, v.get<std::vector<std::uint8_t>>());
    if (auto it = p.find("ServiceData"); it != p.end())
      for (const auto& [uuid, v] :
           it->second.get<std::map<std::string, sdbus::Variant>>())
        a.service_data.emplace_back(uuid, v.get<std::vector<std::uint8_t>>());
    if (auto it = p.find("AdvertisingFlags"); it != p.end()) {
      const auto f = it->second.get<std::vector<std::uint8_t>>();
      if (!f.empty())
        a.flags = f[0];
    }
    if (auto it = p.find("Appearance"); it != p.end())
      a.appearance = it->second.get<std::uint16_t>();
    if (auto it = p.find("AdvertisingData"); it != p.end())
      for (const auto& [type, v] :
           it->second.get<std::map<std::uint8_t, sdbus::Variant>>())
        a.other.emplace_back(type, v.get<std::vector<std::uint8_t>>());
  } catch (...) {
    return std::nullopt;  // a property of a type BlueZ does not document
  }
  if (a.address.empty())
    return std::nullopt;
  return a;
}

bool name_has_owner(sdbus::IConnection& conn, const char* bus_name) {
  try {
    auto dbus =
        sdbus::createProxy(conn, sdbus::ServiceName{"org.freedesktop.DBus"},
                           sdbus::ObjectPath{"/org/freedesktop/DBus"});
    bool owned = false;
    dbus->callMethod("NameHasOwner")
        .onInterface(sdbus::InterfaceName{"org.freedesktop.DBus"})
        .withArguments(std::string{bus_name})
        .storeResultsTo(owned);
    return owned;
  } catch (const sdbus::Error&) {
    return false;
  }
}

// BlueZ backend: snapshot the object tree via ObjectManager.GetManagedObjects
// into a small cached AndroidBtState (first Adapter1 + all Paired Device1),
// rebuilt when the adapter or a device this process hears about changes.
// Synchronous Android reads answer off the cache; only mutations (Powered /
// StartDiscovery / StopDiscovery) call BlueZ.
class BlueZBackend : public IBtBackend {
 public:
  explicit BlueZBackend(std::unique_ptr<sdbus::IConnection> conn)
      : conn_(std::move(conn)) {
    om_ = sdbus::createProxy(*conn_, sdbus::ServiceName{"org.bluez"},
                             sdbus::ObjectPath{"/"});
    // Every process of a4l has a backend, whether or not its app uses
    // Bluetooth, and while anything on the machine scans BlueZ sends a signal
    // for each advertisement heard, tens a second. So a process hears of the
    // adapter and of the devices it has to do with (watch: the paired ones,
    // and those it connects to), and of every device only while it scans or
    // serves (widen). A match on the interface name is the bus daemon's to
    // apply: what does not match does not wake the process.
    base_slots_.push_back(
        listen("interface='org.freedesktop.DBus.Properties',"
               "member='PropertiesChanged',arg0='org.bluez.Adapter1'"));
    // An adapter plugged in or taken out. The rule cannot say "any adapter";
    // BlueZ numbers them from 0.
    for (int i = 0; i < 4; ++i)
      base_slots_.push_back(
          listen("interface='org.freedesktop.DBus.ObjectManager',"
                 "arg0path='/org/bluez/hci" +
                 std::to_string(i) + "'"));
    rebuild();
    conn_->enterEventLoopAsync();
    stop_token_ = shutdown::add(&BlueZBackend::close_for_exit, this);
  }
  ~BlueZBackend() override {
    shutdown::remove(stop_token_);
    drop_links();
    try {
      conn_->leaveEventLoop();
    } catch (...) {
    }
  }

  const char* name() const noexcept override { return "bluez"; }

  AndroidBtState snapshot() const override {
    std::lock_guard<std::mutex> lk(mu_);
    return state_;
  }

  bool set_powered(bool on) override {
    return with_adapter([on](sdbus::IProxy& a) {
      a.setProperty("Powered")
          .onInterface(sdbus::InterfaceName{"org.bluez.Adapter1"})
          .toValue(on);
    });
  }
  bool turn_on() override {
    using std::chrono::milliseconds;
    bool asked = set_powered(true);
    // The block's end reaches BlueZ a moment later, and an adapter that went
    // with the block comes back later still.
    if (!asked && lift_bluetooth_block()) {
      for (int i = 0; i < 10 && !asked; ++i) {
        std::this_thread::sleep_for(milliseconds(500));
        asked = set_powered(true);
      }
    }
    for (int i = 0; asked && i < 50; ++i) {
      if (snapshot().state == kStateOn)
        return true;
      std::this_thread::sleep_for(milliseconds(100));
    }
    return false;
  }
  bool start_discovery() override {
    const bool first = widen(kDiscovery);
    const bool ok = with_adapter([](sdbus::IProxy& a) {
      a.callMethod("StartDiscovery")
          .onInterface(sdbus::InterfaceName{"org.bluez.Adapter1"});
    });
    // A discovery an earlier call started is still on: stop_discovery ends it.
    if (!ok && first)
      narrow(kDiscovery);
    return ok;
  }
  bool stop_discovery() override {
    const bool ok = with_adapter([](sdbus::IProxy& a) {
      a.callMethod("StopDiscovery")
          .onInterface(sdbus::InterfaceName{"org.bluez.Adapter1"});
    });
    narrow(kDiscovery);
    return ok;
  }

  void refresh() override {
    // What is not heard of may have changed unseen: read it again. Not over
    // a change that came meanwhile, which is newer than the answer.
    for (int i = 0; i < 3; ++i) {
      std::uint64_t before = 0;
      {
        std::lock_guard<std::mutex> lk(mu_);
        if (!wide_slots_.empty())
          return;  // everything is heard of
        before = changes_;
      }
      if (load(before))
        return;
    }
  }

  bool connect_device(const std::string& address) override {
    const std::string path = device_path(address);
    watch(path);
    own_link(path);
    const bool ok = with_device(address, [](sdbus::IProxy& d) {
      d.callMethod("Connect").onInterface(
          sdbus::InterfaceName{"org.bluez.Device1"});
    });
    if (!ok)
      disown_link(path);
    return ok;
  }
  bool disconnect_device(const std::string& address) override {
    disown_link(device_path(address));
    return with_device(address, [](sdbus::IProxy& d) {
      d.callMethod("Disconnect")
          .onInterface(sdbus::InterfaceName{"org.bluez.Device1"});
    });
  }

  void set_sink(std::function<void(const AndroidBtState&)> on_change) override {
    std::lock_guard<std::mutex> lk(mu_);
    sink_ = std::move(on_change);
  }

  void set_le_events(LeEvents events) override {
    std::lock_guard<std::mutex> lk(mu_);
    le_ = std::move(events);
  }

  bool le_scan_start() override {
    widen(kScan);
    const bool ok = with_adapter([](sdbus::IProxy& a) {
      // DuplicateData: report each advertisement, not each device once.
      std::map<std::string, sdbus::Variant> filter;
      filter["Transport"] = sdbus::Variant{std::string{"le"}};
      filter["DuplicateData"] = sdbus::Variant{true};
      a.callMethod("SetDiscoveryFilter")
          .onInterface(sdbus::InterfaceName{"org.bluez.Adapter1"})
          .withArguments(filter);
      try {
        a.callMethod("StartDiscovery")
            .onInterface(sdbus::InterfaceName{"org.bluez.Adapter1"});
      } catch (const sdbus::Error& e) {
        // Already discovering for this client (a classic discovery is on).
        if (e.getName().find("InProgress") == std::string::npos)
          throw;
      }
    });
    if (!ok) {
      narrow(kScan);
      return false;
    }
    std::vector<std::string> heard;
    {
      std::lock_guard<std::mutex> lk(mu_);
      le_scanning_ = true;
      for (const auto& [path, props] : device_props_)
        heard.push_back(path);
    }
    // Devices BlueZ is already hearing are not announced again by it.
    for (const std::string& path : heard)
      report_advert(path);
    return true;
  }

  bool le_scan_stop() override {
    {
      std::lock_guard<std::mutex> lk(mu_);
      if (!le_scanning_)
        return true;
      le_scanning_ = false;
    }
    const bool ok = with_adapter([](sdbus::IProxy& a) {
      a.callMethod("StopDiscovery")
          .onInterface(sdbus::InterfaceName{"org.bluez.Adapter1"});
    });
    narrow(kScan);
    return ok;
  }

  bool gatt_connect(const std::string& address) override {
    const std::string path = device_path(address);
    if (path.empty())
      return false;
    watch(path);  // before the call: its signals come before its reply
    own_link(path);
    try {
      // BlueZ gives up on a device that does not answer after about 20 s; the
      // default D-Bus timeout is close to that, so allow more.
      proxy(path)
          .callMethodAsync("Connect")
          .onInterface(sdbus::InterfaceName{kDevice})
          .withTimeout(std::chrono::seconds(45))
          .uponReplyInvoke(
              [this, address, path](std::optional<sdbus::Error> e) {
                const LeEvents le = le_events();
                if (e) {
                  log::i(kTag, "LE connect failed ({})", e->getName());
                  disown_link(path);
                  if (le.connect_failed)
                    le.connect_failed(address);
                  return;
                }
                // Connected already, or just now: say where the link stands.
                // The property changes may have come before this reply.
                report_link(path);
              });
      return true;
    } catch (const sdbus::Error& e) {
      log::w(kTag, "LE connect not started ({})", e.getMessage());
      disown_link(path);
      return false;
    }
  }

  bool gatt_disconnect(const std::string& address) override {
    const std::string path = device_path(address);
    if (path.empty())
      return false;
    disown_link(path);
    try {
      proxy(path)
          .callMethodAsync("Disconnect")
          .onInterface(sdbus::InterfaceName{kDevice})
          .uponReplyInvoke([](std::optional<sdbus::Error>) {});
      return true;
    } catch (const sdbus::Error&) {
      return false;
    }
  }

  std::vector<GattAttribute> gatt_attributes(
      const std::string& address) override {
    std::vector<GattAttribute> out;
    const std::string dev = device_path(address);
    if (dev.empty())
      return out;
    const std::string prefix = dev + "/";
    try {
      ManagedObjects objs;
      om_->callMethod("GetManagedObjects")
          .onInterface(
              sdbus::InterfaceName{"org.freedesktop.DBus.ObjectManager"})
          .storeResultsTo(objs);
      // Services, then characteristics, then descriptors: a parent before
      // what is in it. Paths sort in handle order within a kind.
      for (int kind = 0; kind < 3; ++kind) {
        const char* iface = kind == 0   ? kService
                            : kind == 1 ? kCharacteristic
                                        : kDescriptor;
        for (const auto& [path, ifaces] : objs) {
          if (path.compare(0, prefix.size(), prefix) != 0)
            continue;
          auto it = ifaces.find(iface);
          if (it == ifaces.end())
            continue;
          const PropMap& p = it->second;
          GattAttribute a;
          a.kind = kind;
          a.path = path;
          a.uuid = get_str(p, "UUID");
          if (kind == GattAttribute::kService) {
            a.primary = get_bool(p, "Primary");
          } else if (kind == GattAttribute::kCharacteristic) {
            a.parent = get_path(p, "Service");
            a.properties = gatt_properties(p);
          } else {
            a.parent = get_path(p, "Characteristic");
          }
          out.push_back(std::move(a));
        }
      }
    } catch (const sdbus::Error& e) {
      log::w(kTag, "GetManagedObjects failed ({})", e.getMessage());
    }
    return out;
  }

  bool gatt_read(const std::string& path,
                 bool descriptor,
                 long request) override {
    try {
      proxy(path)
          .callMethodAsync("ReadValue")
          .onInterface(
              sdbus::InterfaceName{descriptor ? kDescriptor : kCharacteristic})
          .withArguments(std::map<std::string, sdbus::Variant>{})
          .uponReplyInvoke([this, request](std::optional<sdbus::Error> e,
                                           std::vector<std::uint8_t> value) {
            const LeEvents le = le_events();
            if (le.read)
              le.read(request, e ? gatt_status(*e, false) : 0, value);
          });
      return true;
    } catch (const sdbus::Error& e) {
      log::w(kTag, "GATT read not started ({})", e.getMessage());
      return false;
    }
  }

  bool gatt_write(const std::string& path,
                  bool descriptor,
                  const std::vector<std::uint8_t>& value,
                  int type,
                  long request) override {
    try {
      std::map<std::string, sdbus::Variant> options;
      if (!descriptor)
        options["type"] =
            sdbus::Variant{std::string{type == kWriteCommand    ? "command"
                                       : type == kWriteReliable ? "reliable"
                                                                : "request"}};
      proxy(path)
          .callMethodAsync("WriteValue")
          .onInterface(
              sdbus::InterfaceName{descriptor ? kDescriptor : kCharacteristic})
          .withArguments(value, options)
          .uponReplyInvoke([this, request](std::optional<sdbus::Error> e) {
            const LeEvents le = le_events();
            if (le.written)
              le.written(request, e ? gatt_status(*e, true) : 0);
          });
      return true;
    } catch (const sdbus::Error& e) {
      log::w(kTag, "GATT write not started ({})", e.getMessage());
      return false;
    }
  }

  bool gatt_notify(const std::string& path,
                   bool enable,
                   long request) override {
    {
      // Before the call: the first notification can come before its reply.
      std::lock_guard<std::mutex> lk(mu_);
      if (enable)
        notifying_.insert(path);
      else
        notifying_.erase(path);
    }
    try {
      proxy(path)
          .callMethodAsync(enable ? "StartNotify" : "StopNotify")
          .onInterface(sdbus::InterfaceName{kCharacteristic})
          .uponReplyInvoke(
              [this, request, path, enable](std::optional<sdbus::Error> e) {
                // Already on is what was asked for.
                const bool failed =
                    e && e->getName().find("InProgress") == std::string::npos;
                if (failed && enable) {
                  std::lock_guard<std::mutex> lk(mu_);
                  notifying_.erase(path);
                }
                const LeEvents le = le_events();
                if (request != 0 && le.written)
                  le.written(request, failed ? gatt_status(*e, true) : 0);
              });
      return true;
    } catch (const sdbus::Error& e) {
      log::w(kTag, "GATT notify not started ({})", e.getMessage());
      return false;
    }
  }

  bool pair(const std::string& address) override {
    const std::string path = device_path(address);
    if (path.empty() || !ensure_agent())
      return false;
    watch(path);
    try {
      // The user may take a while over the question; BlueZ's own limit on a
      // pairing is shorter than this and ends it first.
      proxy(path)
          .callMethodAsync("Pair")
          .onInterface(sdbus::InterfaceName{kDevice})
          .withTimeout(std::chrono::seconds(120))
          .uponReplyInvoke([this, address](std::optional<sdbus::Error> e) {
            // Paired already is what was asked for.
            const bool bonded =
                !e || e->getName().find("AlreadyExists") != std::string::npos;
            if (!bonded)
              log::i(kTag, "pairing failed ({})", e->getName());
            const LeEvents le = le_events();
            if (le.bond_done)
              le.bond_done(address, bonded);
          });
      return true;
    } catch (const sdbus::Error& e) {
      log::w(kTag, "pairing not started ({})", e.getMessage());
      return false;
    }
  }

  bool cancel_pairing(const std::string& address) override {
    const std::string path = device_path(address);
    if (path.empty())
      return false;
    try {
      proxy(path)
          .callMethodAsync("CancelPairing")
          .onInterface(sdbus::InterfaceName{kDevice})
          .uponReplyInvoke([](std::optional<sdbus::Error>) {});
      return true;
    } catch (const sdbus::Error&) {
      return false;
    }
  }

  void pairing_answer(long id, bool accept, const std::string& text) override {
    PendingPairing p;
    {
      std::lock_guard<std::mutex> lk(mu_);
      auto it = pairings_.find(id);
      if (it == pairings_.end())
        return;  // withdrawn meanwhile, or answered twice
      p = std::move(it->second);
      pairings_.erase(it);
    }
    const sdbus::Error rejected{sdbus::Error::Name{"org.bluez.Error.Rejected"},
                                "rejected"};
    try {
      if (p.kind == PairingRequest::kEnterPasskey) {
        std::uint32_t key = 0;
        bool digits = accept && !text.empty() && text.size() <= 6;
        for (const char c : text) {
          digits = digits && c >= '0' && c <= '9';
          key = key * 10 + static_cast<std::uint32_t>(c - '0');
        }
        if (digits)
          p.number.returnResults(key);
        else
          p.number.returnError(rejected);
      } else if (p.kind == PairingRequest::kEnterPin) {
        // A PIN is 1 to 16 characters.
        if (accept && !text.empty() && text.size() <= 16)
          p.text.returnResults(text);
        else
          p.text.returnError(rejected);
      } else if (accept) {
        p.none.returnResults();
      } else {
        p.none.returnError(rejected);
      }
    } catch (const sdbus::Error& e) {
      log::w(kTag, "pairing answer not sent ({})", e.getMessage());
    }
  }

  bool advertise_start(long id, const LeAdvertisement& adv) override {
    const std::string adapter = adapter_path();
    if (adapter.empty())
      return false;
    const std::string path =
        "/org/a4l/bluetooth/advertisement" + std::to_string(id);
    widen(kAdvertise);  // any device may connect
    try {
      auto obj = sdbus::createObject(*conn_, sdbus::ObjectPath{path});
      std::vector<std::string> includes;
      if (adv.include_name)
        includes.emplace_back("local-name");
      if (adv.include_tx_power)
        includes.emplace_back("tx-power");
      std::map<std::uint16_t, sdbus::Variant> maker;
      for (const auto& [company, data] : adv.manufacturer)
        maker[company] = sdbus::Variant{data};
      std::map<std::string, sdbus::Variant> service_data;
      for (const auto& [uuid, data] : adv.service_data)
        service_data[uuid] = sdbus::Variant{data};
      const auto timeout = static_cast<std::uint16_t>(adv.timeout_s);
      std::vector<sdbus::VTableItem> vtable{
          sdbus::registerMethod("Release").implementedAs([] {}),
          sdbus::registerProperty("Type").withGetter(
              [connectable = adv.connectable] {
                return std::string{connectable ? "peripheral" : "broadcast"};
              }),
          sdbus::registerProperty("ServiceUUIDs").withGetter([v = adv.uuids] {
            return v;
          }),
          sdbus::registerProperty("SolicitUUIDs")
              .withGetter([v = adv.solicit_uuids] { return v; }),
          sdbus::registerProperty("ManufacturerData").withGetter([maker] {
            return maker;
          }),
          sdbus::registerProperty("ServiceData").withGetter([service_data] {
            return service_data;
          }),
          sdbus::registerProperty("Includes").withGetter([includes] {
            return includes;
          }),
          sdbus::registerProperty("Timeout").withGetter(
              [timeout] { return timeout; })};
      // Android marks a connectable advertisement general discoverable. BlueZ
      // sets the flag only while the adapter is discoverable unless the
      // advertisement asks, and a scanner drops one without it. A broadcast
      // must not carry the property.
      if (adv.connectable)
        vtable.emplace_back(
            sdbus::registerProperty("Discoverable").withGetter([] {
              return true;
            }));
      obj->addVTable(std::move(vtable))
          .forInterface(sdbus::InterfaceName{"org.bluez.LEAdvertisement1"});
      {
        std::lock_guard<std::mutex> lk(mu_);
        advertisements_[id] = std::move(obj);
      }
      // Asynchronous: BlueZ reads the object's properties before it answers.
      proxy(adapter)
          .callMethodAsync("RegisterAdvertisement")
          .onInterface(sdbus::InterfaceName{"org.bluez.LEAdvertisingManager1"})
          .withArguments(sdbus::ObjectPath{path},
                         std::map<std::string, sdbus::Variant>{})
          .uponReplyInvoke([this, id](std::optional<sdbus::Error> e) {
            if (e) {
              log::i(kTag, "advertising not started ({})", e->getName());
              drop_advertisement(id);
            }
            const LeEvents le = le_events();
            if (le.advertising)
              le.advertising(id, e ? advertise_error(*e) : 0);
          });
      return true;
    } catch (const sdbus::Error& e) {
      log::w(kTag, "advertising not started ({})", e.getMessage());
      drop_advertisement(id);
      return false;
    }
  }

  bool advertise_stop(long id) override {
    {
      std::lock_guard<std::mutex> lk(mu_);
      if (advertisements_.count(id) == 0)
        return false;
    }
    const std::string adapter = adapter_path();
    const std::string path =
        "/org/a4l/bluetooth/advertisement" + std::to_string(id);
    try {
      // The object goes when BlueZ has let go of it.
      proxy(adapter)
          .callMethodAsync("UnregisterAdvertisement")
          .onInterface(sdbus::InterfaceName{"org.bluez.LEAdvertisingManager1"})
          .withArguments(sdbus::ObjectPath{path})
          .uponReplyInvoke([this, id](std::optional<sdbus::Error>) {
            drop_advertisement(id);
          });
      return true;
    } catch (const sdbus::Error&) {
      drop_advertisement(id);
      return false;
    }
  }

  bool server_add(long service, const ServerService& svc) override {
    const std::string adapter = adapter_path();
    if (adapter.empty())
      return false;
    // One application a service: BlueZ takes an application whole, and an app
    // adds its services one at a time.
    const std::string root =
        "/org/a4l/bluetooth/gatt/app" + std::to_string(service);
    const std::string svc_path = root + "/service";
    auto app = std::make_unique<ServerApp>();
    widen(kServe);  // any device may connect
    try {
      app->root = sdbus::createObject(*conn_, sdbus::ObjectPath{root});
      app->root->addObjectManager();
      auto s = sdbus::createObject(*conn_, sdbus::ObjectPath{svc_path});
      s->addVTable(sdbus::registerProperty("UUID").withGetter(
                       [u = svc.uuid] { return u; }),
                   sdbus::registerProperty("Primary").withGetter(
                       [p = svc.primary] { return p; }))
          .forInterface(sdbus::InterfaceName{kService});
      app->objects.push_back(std::move(s));
      std::map<int, std::string> char_paths;
      for (const ServerAttribute& a : svc.attributes) {
        if (a.descriptor)
          continue;
        const std::string path = svc_path + "/char" + std::to_string(a.index);
        char_paths[a.index] = path;
        app->objects.push_back(
            serve_attribute(*app, service, a, path, svc_path));
      }
      for (const ServerAttribute& a : svc.attributes) {
        auto parent = char_paths.find(a.parent);
        if (!a.descriptor || parent == char_paths.end())
          continue;
        app->objects.push_back(
            serve_attribute(*app, service, a,
                            parent->second + "/desc" + std::to_string(a.index),
                            parent->second));
      }
      {
        std::lock_guard<std::mutex> lk(mu_);
        servers_[service] = std::move(app);
      }
      // Asynchronous: BlueZ asks the tree what is in it before it answers.
      proxy(adapter)
          .callMethodAsync("RegisterApplication")
          .onInterface(sdbus::InterfaceName{"org.bluez.GattManager1"})
          .withArguments(sdbus::ObjectPath{root},
                         std::map<std::string, sdbus::Variant>{})
          .uponReplyInvoke([this, service](std::optional<sdbus::Error> e) {
            if (e) {
              log::i(kTag, "GATT service not registered ({})", e->getName());
              drop_server(service);
            }
            const LeEvents le = le_events();
            if (le.server_added)
              le.server_added(service, !e);
          });
      return true;
    } catch (const sdbus::Error& e) {
      log::w(kTag, "GATT service not served ({})", e.getMessage());
      drop_server(service);
      return false;
    }
  }

  bool server_remove(long service) override {
    {
      std::lock_guard<std::mutex> lk(mu_);
      if (servers_.count(service) == 0)
        return false;
    }
    const std::string root =
        "/org/a4l/bluetooth/gatt/app" + std::to_string(service);
    try {
      proxy(adapter_path())
          .callMethodAsync("UnregisterApplication")
          .onInterface(sdbus::InterfaceName{"org.bluez.GattManager1"})
          .withArguments(sdbus::ObjectPath{root})
          .uponReplyInvoke([this, service](std::optional<sdbus::Error>) {
            drop_server(service);
          });
      return true;
    } catch (const sdbus::Error&) {
      drop_server(service);
      return false;
    }
  }

  void server_respond(long request,
                      int status,
                      const std::vector<std::uint8_t>& value) override {
    PendingRequest p;
    {
      std::lock_guard<std::mutex> lk(mu_);
      auto it = requests_.find(request);
      if (it == requests_.end())
        return;  // answered already, or its service is gone
      p = std::move(it->second);
      requests_.erase(it);
    }
    try {
      if (status != 0) {
        if (p.write)
          p.written.returnError(server_error(status));
        else
          p.read.returnError(server_error(status));
      } else if (p.write) {
        p.written.returnResults();
      } else {
        p.read.returnResults(value);
      }
    } catch (const sdbus::Error& e) {
      log::w(kTag, "GATT response not sent ({})", e.getMessage());
    }
  }

  bool server_notify(long service,
                     int index,
                     const std::vector<std::uint8_t>& value) override {
    sdbus::IObject* obj = nullptr;
    {
      std::lock_guard<std::mutex> lk(mu_);
      auto it = servers_.find(service);
      if (it == servers_.end())
        return false;
      auto c = it->second->characteristics.find(index);
      if (c == it->second->characteristics.end())
        return false;
      it->second->values[index] = value;
      obj = c->second;
    }
    try {
      // BlueZ sends the notification when the characteristic's Value changes.
      obj->emitPropertiesChangedSignal(sdbus::InterfaceName{kCharacteristic},
                                       {sdbus::PropertyName{"Value"}});
      return true;
    } catch (const sdbus::Error& e) {
      log::w(kTag, "GATT notification not sent ({})", e.getMessage());
      return false;
    }
  }

  int gatt_mtu(const std::string& address) override {
    const std::string dev = device_path(address);
    if (dev.empty())
      return 0;
    const std::string prefix = dev + "/";
    try {
      ManagedObjects objs;
      om_->callMethod("GetManagedObjects")
          .onInterface(
              sdbus::InterfaceName{"org.freedesktop.DBus.ObjectManager"})
          .storeResultsTo(objs);
      for (const auto& [path, ifaces] : objs) {
        if (path.compare(0, prefix.size(), prefix) != 0)
          continue;
        auto it = ifaces.find(kCharacteristic);
        if (it == ifaces.end())
          continue;
        if (auto m = it->second.find("MTU"); m != it->second.end())
          return m->second.get<std::uint16_t>();
      }
    } catch (...) {
    }
    return 0;
  }

  // BlueZ has no property for the transport. A device has a Class only when it
  // was seen over BR/EDR; a random address, or the flags or raw fields of an
  // advertisement, only when it was heard over LE. One with neither mark was
  // not found by inquiry, so it is taken as LE.
  bool device_uuids(const std::string& address,
                    std::vector<std::string>* out) override {
    const std::string path = device_path(address);
    std::lock_guard<std::mutex> lk(mu_);
    auto it = device_props_.find(path);
    if (it == device_props_.end())
      return false;
    auto u = it->second.find("UUIDs");
    if (u == it->second.end())
      return false;
    try {
      *out = u->second.get<std::vector<std::string>>();
      return true;
    } catch (...) {
      return false;
    }
  }

  int device_type(const std::string& address) override {
    const std::string path = device_path(address);
    std::lock_guard<std::mutex> lk(mu_);
    auto it = device_props_.find(path);
    if (it == device_props_.end())
      return 0;
    const PropMap& p = it->second;
    const bool classic = get_u32(p, "Class") != 0;
    const bool le = get_str(p, "AddressType") == "random" ||
                    p.count("AdvertisingFlags") != 0 ||
                    p.count("AdvertisingData") != 0;
    if (!classic)
      return 2;
    return le ? 3 : 1;
  }

  int device_rssi(const std::string& address) override {
    const std::string path = device_path(address);
    std::lock_guard<std::mutex> lk(mu_);
    auto it = device_props_.find(path);
    if (it == device_props_.end())
      return 127;
    auto r = it->second.find("RSSI");
    if (r == it->second.end())
      return 127;
    try {
      return r->second.get<std::int16_t>();
    } catch (...) {
      return 127;
    }
  }

 private:
  template <class F>
  bool with_adapter(F&& fn) {
    std::string path;
    {
      std::lock_guard<std::mutex> lk(mu_);
      path = adapter_path_;
    }
    if (path.empty())
      return false;
    try {
      auto a = sdbus::createProxy(*conn_, sdbus::ServiceName{"org.bluez"},
                                  sdbus::ObjectPath{path});
      fn(*a);
      return true;
    } catch (const sdbus::Error& e) {
      log::w(kTag, "adapter op failed ({})", e.getMessage());
      return false;
    }
  }
  template <class F>
  bool with_device(const std::string& address, F&& fn) {
    const std::string path = device_path(address);
    if (path.empty())
      return false;
    try {
      auto d = sdbus::createProxy(*conn_, sdbus::ServiceName{"org.bluez"},
                                  sdbus::ObjectPath{path});
      fn(*d);
      return true;
    } catch (const sdbus::Error& e) {
      log::w(kTag, "device op failed ({})", e.getMessage());
      return false;
    }
  }

  void rebuild() {
    load(std::nullopt);
    notify();
  }

  // Reads BlueZ's objects into the cache. With `unless_changed`, only if no
  // change has been taken in since that count; false when one has.
  bool load(std::optional<std::uint64_t> unless_changed) {
    AndroidBtState st;
    std::string adapter_path;
    std::map<std::string, PropMap> device_props;
    try {
      ManagedObjects objs;
      om_->callMethod("GetManagedObjects")
          .onInterface(
              sdbus::InterfaceName{"org.freedesktop.DBus.ObjectManager"})
          .storeResultsTo(objs);
      for (const auto& [path, ifaces] : objs) {
        if (auto ad = ifaces.find("org.bluez.Adapter1");
            ad != ifaces.end() && adapter_path.empty()) {
          adapter_path = path;
          const PropMap& p = ad->second;
          st.present = true;
          st.state = get_bool(p, "Powered") ? kStateOn : kStateOff;
          st.address = get_str(p, "Address");
          st.name = get_str(p, "Alias");
          if (st.name.empty())
            st.name = get_str(p, "Name");
          st.discovering = get_bool(p, "Discovering");
        }
        if (auto dv = ifaces.find("org.bluez.Device1"); dv != ifaces.end()) {
          const PropMap& p = dv->second;
          BtDevice d;
          d.address = get_str(p, "Address");
          d.name = get_str(p, "Alias");
          if (d.name.empty())
            d.name = get_str(p, "Name");
          d.path = path;
          d.cls = static_cast<int>(get_u32(p, "Class"));
          d.bond_state = get_bool(p, "Paired") ? kBondBonded : kBondNone;
          d.connected = get_bool(p, "Connected");
          d.a2dp = has_a2dp(p);
          st.devices.push_back(
              std::move(d));  // all devices; JNI filters bonded
          device_props[path] = p;
        }
      }
    } catch (const sdbus::Error& e) {
      log::w(kTag, "GetManagedObjects failed ({})", e.getMessage());
      if (unless_changed)
        return true;  // what is known stands
    }

    std::vector<std::string> paired;
    for (const BtDevice& d : st.devices)
      if (d.bond_state == kBondBonded)
        paired.push_back(d.path);
    {
      std::lock_guard<std::mutex> lk(mu_);
      if (unless_changed && *unless_changed != changes_)
        return false;
      ++changes_;
      state_ = st;
      if (!adapter_path.empty())
        adapter_path_ = adapter_path;
      device_props_ = std::move(device_props);
      std::erase_if(disconnect_reason_, [this](const auto& r) {
        return device_props_.count(r.first) == 0;
      });
    }
    for (const std::string& path : paired)
      watch(path);
    return true;
  }

  // ── What is heard of ──
  // Reasons to hear of every device.
  static constexpr unsigned kScan = 1, kDiscovery = 2, kAdvertise = 4,
                            kServe = 8, kMany = 16;

  sdbus::Slot listen(const std::string& rule) {
    return conn_->addMatch(
        "type='signal',sender='org.bluez'," + rule,
        [this](sdbus::Message msg) { on_signal(msg); }, sdbus::return_slot);
  }

  // Hear of one device from here on: its properties, its characteristics'
  // values, why its link went, and its removal. Kept while the process runs:
  // an app has to do with few devices.
  void watch(const std::string& path) {
    if (path.empty())
      return;
    bool many = false;
    {
      std::lock_guard<std::mutex> lk(mu_);
      if (watched_.count(path) != 0)
        return;
      many = watched_.size() >= kMaxWatched;
    }
    if (many) {
      widen(kMany);
      return;
    }
    // Not under the lock: the bus has one of its own, held while a signal is
    // handled, and the handlers take this one.
    std::vector<sdbus::Slot> slots;
    try {
      slots.push_back(listen("path_namespace='" + path + "'"));
      slots.push_back(
          listen("interface='org.freedesktop.DBus.ObjectManager',"
                 "arg0path='" +
                 path + "'"));
    } catch (const sdbus::Error& e) {
      log::w(kTag, "a device is not listened to ({})", e.getMessage());
      return;
    }
    std::lock_guard<std::mutex> lk(mu_);
    watched_.try_emplace(path, std::move(slots));
  }

  // Hear of every device while there is a reason to. True if this reason is
  // a new one.
  bool widen(unsigned reason) {
    bool first = false;
    {
      std::lock_guard<std::mutex> lk(mu_);
      first = (wide_ & reason) == 0;
      wide_ |= reason;
      if (!wide_slots_.empty())
        return first;
    }
    std::vector<sdbus::Slot> slots;
    try {
      slots.push_back(listen("interface='org.freedesktop.DBus.ObjectManager'"));
      slots.push_back(
          listen("interface='org.freedesktop.DBus.Properties',"
                 "member='PropertiesChanged',arg0='org.bluez.Device1'"));
      slots.push_back(
          listen("interface='org.bluez.Device1',member='Disconnected'"));
    } catch (const sdbus::Error& e) {
      log::w(kTag, "devices are not listened to ({})", e.getMessage());
      return first;
    }
    refresh();  // what was missed until now
    std::lock_guard<std::mutex> lk(mu_);
    if (wide_ != 0 && wide_slots_.empty())
      wide_slots_.swap(slots);
    return first;
  }
  void narrow(unsigned reason) {
    std::vector<sdbus::Slot> gone;  // let go of after the lock, as in watch
    std::lock_guard<std::mutex> lk(mu_);
    wide_ &= ~reason;
    if (wide_ == 0)
      gone.swap(wide_slots_);
  }

  // Every signal listened to. One that two rules match is handed over twice,
  // one after the other: the second is dropped.
  void on_signal(sdbus::Message& msg) {
    const std::uint64_t cookie = msg.getCookie();
    if (cookie != 0 && cookie == last_cookie_)
      return;
    last_cookie_ = cookie;
    const char* iface = msg.getInterfaceName();
    const char* member = msg.getMemberName();
    if (iface == nullptr || member == nullptr)
      return;
    const std::string_view i = iface, m = member;
    if (i == "org.freedesktop.DBus.Properties" && m == "PropertiesChanged")
      on_properties_changed(msg);
    else if (i == kDevice && m == "Disconnected")
      on_disconnected(msg);
    else if (i == "org.freedesktop.DBus.ObjectManager")
      on_objects(msg, m == "InterfacesAdded");
  }

  void on_objects(sdbus::Message& msg, bool added) {
    sdbus::ObjectPath path;
    IfaceMap ifaces;
    try {
      msg >> path;
      if (added)
        msg >> ifaces;
    } catch (const sdbus::Error&) {
      return;
    }
    rebuild();
    if (ifaces.count(kDevice) != 0) {
      report_advert(path);  // a device first heard
      report_link(path);    // or one that connected to this machine
    }
  }

  // Device1.Disconnected(reason, message): kept until the link is reported.
  void on_disconnected(sdbus::Message& msg) {
    const char* raw_path = msg.getPath();
    if (raw_path == nullptr)
      return;
    std::string reason;
    try {
      msg >> reason;
    } catch (const sdbus::Error&) {
      return;
    }
    int status = 0;
    if (reason == "org.bluez.Reason.Timeout")
      status = 8;  // HCI connection timeout
    else if (reason == "org.bluez.Reason.Remote")
      status = 19;  // HCI remote user terminated connection
    else if (reason == "org.bluez.Reason.Local" ||
             reason == "org.bluez.Reason.Suspend")
      status = 22;  // HCI connection terminated by local host
    else if (reason == "org.bluez.Reason.Authentication")
      status = 5;  // HCI authentication failure
    std::lock_guard<std::mutex> lk(mu_);
    if (device_props_.count(raw_path) != 0)
      disconnect_reason_[raw_path] = status;
  }

  // One PropertiesChanged from BlueZ: (interface, changed, invalidated).
  void on_properties_changed(sdbus::Message& msg) {
    const char* raw_path = msg.getPath();
    if (raw_path == nullptr)
      return;
    const std::string path = raw_path;
    std::string iface;
    PropMap changed;
    std::vector<std::string> invalidated;
    try {
      msg >> iface >> changed >> invalidated;
    } catch (const sdbus::Error&) {
      return;
    }
    if (iface == "org.bluez.Adapter1") {
      rebuild();
      return;
    }
    if (iface == kCharacteristic) {
      auto v = changed.find("Value");
      if (v == changed.end())
        return;
      // BlueZ also sets Value after a read; only a characteristic with
      // notifications on is reported, as Android reports only those.
      LeEvents le;
      {
        std::lock_guard<std::mutex> lk(mu_);
        if (notifying_.count(path) == 0)
          return;
        le = le_;
      }
      try {
        if (le.changed)
          le.changed(path, v->second.get<std::vector<std::uint8_t>>());
      } catch (...) {
      }
      return;
    }
    if (iface != kDevice)
      return;
    bool scanning = false;
    {
      std::lock_guard<std::mutex> lk(mu_);
      ++changes_;
      PropMap& props = device_props_[path];
      for (const auto& [k, v] : changed)
        props[k] = v;
      for (const std::string& k : invalidated)
        props.erase(k);
      scanning = le_scanning_;
      // A link that went is not this process's to drop any more: the next
      // one to the device may be another program's.
      if (auto c = changed.find("Connected");
          c != changed.end() && !get_bool(changed, "Connected"))
        opened_.erase(path);
    }
    const bool link = changed.count("Connected") != 0 ||
                      changed.count("ServicesResolved") != 0;
    // What the adapter state carries of a device (name, bond, connected).
    if (link || changed.count("Paired") != 0 || changed.count("Alias") != 0 ||
        changed.count("Name") != 0)
      rebuild();
    if (link)
      report_link(path);
    if (scanning &&
        (changed.count("RSSI") != 0 || changed.count("ManufacturerData") != 0 ||
         changed.count("ServiceData") != 0 ||
         changed.count("AdvertisingData") != 0))
      report_advert(path);
  }

  void report_advert(const std::string& path) {
    std::optional<LeAdvert> a;
    LeEvents le;
    {
      std::lock_guard<std::mutex> lk(mu_);
      if (!le_scanning_)
        return;
      auto it = device_props_.find(path);
      if (it == device_props_.end())
        return;
      a = advert_of(it->second);
      le = le_;
    }
    if (a && le.advert)
      le.advert(*a);
  }

  void report_link(const std::string& path) {
    std::string address;
    bool connected = false, resolved = false;
    int reason = 0;
    LeEvents le;
    {
      std::lock_guard<std::mutex> lk(mu_);
      auto it = device_props_.find(path);
      if (it == device_props_.end())
        return;
      address = get_str(it->second, "Address");
      connected = get_bool(it->second, "Connected");
      resolved = get_bool(it->second, "ServicesResolved");
      le = le_;
      // The reason is for the link that has just gone, and for no later one.
      if (auto r = disconnect_reason_.find(path);
          r != disconnect_reason_.end()) {
        if (!connected)
          reason = r->second;
        disconnect_reason_.erase(r);
      }
    }
    // A link dropped because the process is ending is not told to the app:
    // on Android its process is gone by then, and no callback runs.
    if (shutdown::closing())
      return;
    if (!address.empty() && le.link)
      le.link(address, connected, resolved, reason);
  }

  // The links this process made are its own to drop. BlueZ keeps a link that
  // Device1.Connect made after the program that asked has gone, and a
  // peripheral that takes one central stops advertising while it is held: the
  // next run of the app found nothing. Android drops an app's links when its
  // process ends. A device that was connected before the app asked, a headset
  // the desktop uses, is not this process's and is left.
  void own_link(const std::string& path) {
    if (path.empty())
      return;
    std::lock_guard<std::mutex> lk(mu_);
    auto it = device_props_.find(path);
    if (it != device_props_.end() && get_bool(it->second, "Connected"))
      return;
    if (opened_.size() < kMaxOpened)
      opened_.insert(path);
  }
  void disown_link(const std::string& path) {
    std::lock_guard<std::mutex> lk(mu_);
    opened_.erase(path);
  }
  // Disconnects each link this process made, or was still making, and waits
  // for BlueZ to say so: the process ends right after, and a call not yet
  // sent would be lost. Bounded: a second for each, and the process's grace
  // (log/shutdown.h) over all.
  void drop_links() noexcept {
    std::set<std::string> mine;
    {
      std::lock_guard<std::mutex> lk(mu_);
      mine.swap(opened_);
    }
    if (mine.empty())
      return;
    std::size_t confirmed = 0, failed = 0;
    for (const std::string& path : mine) {
      try {
        auto d = sdbus::createProxy(*conn_, sdbus::ServiceName{"org.bluez"},
                                    sdbus::ObjectPath{path});
        d->callMethod("Disconnect")
            .onInterface(sdbus::InterfaceName{kDevice})
            .withTimeout(std::chrono::seconds(1));
        ++confirmed;
      } catch (const sdbus::Error& e) {
        // BlueZ has the call and drops the link, and answers about two
        // seconds later, when the link has gone: longer than is waited here.
        if (!is_timeout(e)) {
          ++failed;
          log::w(kTag, "a link was not dropped ({})", e.getName());
        }
      } catch (...) {
        ++failed;
      }
    }
    log::i(kTag,
           "asked BlueZ to drop {} link(s) this process made: {} confirmed, "
           "{} refused, {} not answered yet",
           mine.size(), confirmed, failed, mine.size() - confirmed - failed);
  }
  static bool is_timeout(const sdbus::Error& e) {
    const std::string name = e.getName();
    return name.find("Timeout") != std::string::npos ||
           name.find("TimedOut") != std::string::npos ||
           name.find("ETIMEDOUT") != std::string::npos ||
           name.find("NoReply") != std::string::npos;
  }
  static void close_for_exit(void* self) {
    static_cast<BlueZBackend*>(self)->drop_links();
  }

  LeEvents le_events() {
    std::lock_guard<std::mutex> lk(mu_);
    return le_;
  }

  // A GATT service a4l serves for an app: its application root, the objects
  // under it, the characteristics by index (for notifications), and the value
  // each last notified (what the Value property reads as).
  struct ServerApp {
    std::unique_ptr<sdbus::IObject> root;
    std::vector<std::unique_ptr<sdbus::IObject>> objects;
    std::map<int, sdbus::IObject*> characteristics;
    std::map<int, std::vector<std::uint8_t>> values;
  };
  // A remote device's request the app has yet to answer.
  struct PendingRequest {
    bool write = false;
    long service = 0;
    sdbus::Result<std::vector<std::uint8_t>> read;
    sdbus::Result<> written;
  };

  std::string adapter_path() {
    std::lock_guard<std::mutex> lk(mu_);
    return adapter_path_;
  }

  void drop_server(long service) {
    bool last = false;
    {
      std::unique_ptr<ServerApp> gone;
      std::lock_guard<std::mutex> lk(mu_);
      auto it = servers_.find(service);
      if (it != servers_.end()) {
        gone = std::move(it->second);
        servers_.erase(it);
      }
      // Requests still open are BlueZ's to time out; they cannot be answered
      // through objects that are gone.
      for (auto r = requests_.begin(); r != requests_.end();)
        r = r->second.service == service ? requests_.erase(r) : std::next(r);
      last = servers_.empty();
    }
    if (last)
      narrow(kServe);
  }

  void drop_advertisement(long id) {
    bool last = false;
    {
      std::lock_guard<std::mutex> lk(mu_);
      advertisements_.erase(id);
      last = advertisements_.empty();
    }
    if (last)
      narrow(kAdvertise);
  }

  // The fields of a request's options BlueZ passes with ReadValue and
  // WriteValue: device (o), offset (q), mtu (q).
  void fill_request(ServerRequest& r,
                    const std::map<std::string, sdbus::Variant>& options) {
    try {
      if (auto it = options.find("device"); it != options.end())
        r.address = address_of(it->second.get<sdbus::ObjectPath>());
      if (auto it = options.find("offset"); it != options.end())
        r.offset = it->second.get<std::uint16_t>();
      if (auto it = options.find("mtu"); it != options.end())
        r.mtu = it->second.get<std::uint16_t>();
    } catch (...) {
    }
  }

  // The object for one characteristic or descriptor of a served service.
  std::unique_ptr<sdbus::IObject> serve_attribute(ServerApp& app,
                                                  long service,
                                                  const ServerAttribute& a,
                                                  const std::string& path,
                                                  const std::string& parent) {
    auto obj = sdbus::createObject(*conn_, sdbus::ObjectPath{path});
    const int index = a.index;
    auto read = [this, service, index](
                    sdbus::Result<std::vector<std::uint8_t>>&& result,
                    std::map<std::string, sdbus::Variant> options) {
      ServerRequest r;
      r.service = service;
      r.index = index;
      fill_request(r, options);
      LeEvents le;
      {
        std::lock_guard<std::mutex> lk(mu_);
        r.id = next_request_++;
        PendingRequest p;
        p.service = service;
        p.read = std::move(result);
        requests_[r.id] = std::move(p);
        le = le_;
      }
      if (le.server_request)
        le.server_request(r);
      else
        server_respond(r.id, 0x101, {});
    };
    auto write = [this, service, index](
                     sdbus::Result<>&& result, std::vector<std::uint8_t> value,
                     std::map<std::string, sdbus::Variant> options) {
      ServerRequest r;
      r.service = service;
      r.index = index;
      r.write = true;
      r.value = std::move(value);
      fill_request(r, options);
      // A write command wants no answer; BlueZ's call is answered at once.
      bool command = false;
      try {
        if (auto it = options.find("type"); it != options.end())
          command = it->second.get<std::string>() == "command";
      } catch (...) {
      }
      LeEvents le;
      {
        std::lock_guard<std::mutex> lk(mu_);
        le = le_;
        if (!command && le.server_request) {
          r.id = next_request_++;
          PendingRequest p;
          p.write = true;
          p.service = service;
          p.written = std::move(result);
          requests_[r.id] = std::move(p);
        }
      }
      if (r.id == 0) {
        if (le.server_request)
          result.returnResults();
        else
          result.returnError(server_error(0x101));
      }
      if (le.server_request)
        le.server_request(r);
    };
    if (a.descriptor) {
      obj->addVTable(
             sdbus::registerMethod("ReadValue").implementedAs(std::move(read)),
             sdbus::registerMethod("WriteValue")
                 .implementedAs(std::move(write)),
             sdbus::registerProperty("UUID").withGetter(
                 [u = a.uuid] { return u; }),
             sdbus::registerProperty("Characteristic").withGetter([parent] {
               return sdbus::ObjectPath{parent};
             }),
             sdbus::registerProperty("Flags").withGetter(
                 [f = server_flags(a)] { return f; }))
          .forInterface(sdbus::InterfaceName{kDescriptor});
      return obj;
    }
    auto subscribe = [this, service, index](bool enable) {
      const LeEvents le = le_events();
      if (le.server_subscribed)
        le.server_subscribed(service, index, enable);
    };
    ServerApp* const app_ptr = &app;
    obj->addVTable(
           sdbus::registerMethod("ReadValue").implementedAs(std::move(read)),
           sdbus::registerMethod("WriteValue").implementedAs(std::move(write)),
           sdbus::registerMethod("StartNotify").implementedAs([subscribe] {
             subscribe(true);
           }),
           sdbus::registerMethod("StopNotify").implementedAs([subscribe] {
             subscribe(false);
           }),
           // A device acknowledged an indication.
           sdbus::registerMethod("Confirm").implementedAs([] {}),
           sdbus::registerProperty("UUID").withGetter(
               [u = a.uuid] { return u; }),
           sdbus::registerProperty("Service").withGetter(
               [parent] { return sdbus::ObjectPath{parent}; }),
           sdbus::registerProperty("Flags").withGetter(
               [f = server_flags(a)] { return f; }),
           sdbus::registerProperty("Value").withGetter([this, app_ptr, index] {
             std::lock_guard<std::mutex> lk(mu_);
             auto it = app_ptr->values.find(index);
             return it != app_ptr->values.end() ? it->second
                                                : std::vector<std::uint8_t>{};
           }))
        .forInterface(sdbus::InterfaceName{kCharacteristic});
    app.characteristics[index] = obj.get();
    return obj;
  }

  // A step BlueZ is waiting on: the call to answer, by the kind of answer.
  struct PendingPairing {
    int kind = PairingRequest::kConsent;
    sdbus::Result<> none;
    sdbus::Result<std::uint32_t> number;
    sdbus::Result<std::string> text;
  };

  std::string address_of(const std::string& device_path) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = device_props_.find(device_path);
    return it != device_props_.end() ? get_str(it->second, "Address")
                                     : std::string{};
  }

  // Hand a step to the user. `pending` holds the call to answer, if it is one
  // that is answered.
  void ask(PairingRequest request, PendingPairing* pending) {
    LeEvents le;
    {
      std::lock_guard<std::mutex> lk(mu_);
      request.id = next_pairing_++;
      if (pending != nullptr)
        pairings_[request.id] = std::move(*pending);
      le = le_;
    }
    if (le.pairing) {
      le.pairing(request);
    } else if (pending != nullptr) {
      pairing_answer(request.id, false, {});  // nobody to ask
    }
  }

  // a4l's pairing agent: the object BlueZ calls to have a pairing confirmed.
  // Registered for this connection's own pairings, not as the machine's
  // default agent: a pairing someone else starts is not a4l's to answer.
  bool ensure_agent() {
    std::lock_guard<std::mutex> lk(agent_mu_);
    if (agent_)
      return true;
    try {
      auto obj = sdbus::createObject(*conn_, sdbus::ObjectPath{kAgentPath});
      obj->addVTable(
             sdbus::registerMethod("Release").implementedAs([] {}),
             sdbus::registerMethod("RequestConfirmation")
                 .implementedAs([this](sdbus::Result<>&& result,
                                       sdbus::ObjectPath device,
                                       std::uint32_t passkey) {
                   PendingPairing p;
                   p.kind = PairingRequest::kConfirm;
                   p.none = std::move(result);
                   PairingRequest r;
                   r.address = address_of(device);
                   r.kind = p.kind;
                   r.passkey = passkey;
                   ask(std::move(r), &p);
                 }),
             sdbus::registerMethod("RequestAuthorization")
                 .implementedAs([this](sdbus::Result<>&& result,
                                       sdbus::ObjectPath device) {
                   PendingPairing p;
                   p.kind = PairingRequest::kConsent;
                   p.none = std::move(result);
                   PairingRequest r;
                   r.address = address_of(device);
                   r.kind = p.kind;
                   ask(std::move(r), &p);
                 }),
             sdbus::registerMethod("RequestPasskey")
                 .implementedAs([this](sdbus::Result<std::uint32_t>&& result,
                                       sdbus::ObjectPath device) {
                   PendingPairing p;
                   p.kind = PairingRequest::kEnterPasskey;
                   p.number = std::move(result);
                   PairingRequest r;
                   r.address = address_of(device);
                   r.kind = p.kind;
                   ask(std::move(r), &p);
                 }),
             sdbus::registerMethod("RequestPinCode")
                 .implementedAs([this](sdbus::Result<std::string>&& result,
                                       sdbus::ObjectPath device) {
                   PendingPairing p;
                   p.kind = PairingRequest::kEnterPin;
                   p.text = std::move(result);
                   PairingRequest r;
                   r.address = address_of(device);
                   r.kind = p.kind;
                   ask(std::move(r), &p);
                 }),
             sdbus::registerMethod("DisplayPasskey")
                 .implementedAs([this](sdbus::ObjectPath device,
                                       std::uint32_t passkey,
                                       std::uint16_t entered) {
                   if (entered != 0)
                     return;  // progress of the typing; shown once
                   PairingRequest r;
                   r.address = address_of(device);
                   r.kind = PairingRequest::kShowPasskey;
                   r.passkey = passkey;
                   ask(std::move(r), nullptr);
                 }),
             sdbus::registerMethod("DisplayPinCode")
                 .implementedAs(
                     [this](sdbus::ObjectPath device, std::string pin) {
                       PairingRequest r;
                       r.address = address_of(device);
                       r.kind = PairingRequest::kShowPin;
                       r.pin = std::move(pin);
                       ask(std::move(r), nullptr);
                     }),
             // A profile of a device this connection paired wants to connect.
             sdbus::registerMethod("AuthorizeService")
                 .implementedAs([](sdbus::ObjectPath, std::string) {}),
             sdbus::registerMethod("Cancel").implementedAs([this] {
               LeEvents le;
               {
                 std::lock_guard<std::mutex> lk2(mu_);
                 pairings_.clear();  // BlueZ no longer waits on any of them
                 le = le_;
               }
               if (le.pairing_cancelled)
                 le.pairing_cancelled();
             }))
          .forInterface(sdbus::InterfaceName{kAgent});
      auto manager = sdbus::createProxy(*conn_, sdbus::ServiceName{"org.bluez"},
                                        sdbus::ObjectPath{"/org/bluez"});
      manager->callMethod("RegisterAgent")
          .onInterface(sdbus::InterfaceName{"org.bluez.AgentManager1"})
          .withArguments(sdbus::ObjectPath{kAgentPath},
                         std::string{"KeyboardDisplay"});
      agent_ = std::move(obj);
      return true;
    } catch (const sdbus::Error& e) {
      log::w(kTag, "no pairing agent ({})", e.getMessage());
      return false;
    }
  }

  std::string device_path(const std::string& address) {
    std::string path = known_path(address);
    if (path.empty()) {
      refresh();  // BlueZ may have come to know it unheard
      path = known_path(address);
    }
    return path;
  }
  std::string known_path(const std::string& address) {
    std::lock_guard<std::mutex> lk(mu_);
    for (const BtDevice& d : state_.devices)
      if (d.address == address)
        return d.path;
    return {};
  }

  // One proxy an object, kept: a pending async call belongs to its proxy.
  sdbus::IProxy& proxy(const std::string& path) {
    std::lock_guard<std::mutex> lk(proxy_mu_);
    std::unique_ptr<sdbus::IProxy>& p = proxies_[path];
    if (!p)
      p = sdbus::createProxy(*conn_, sdbus::ServiceName{"org.bluez"},
                             sdbus::ObjectPath{path});
    return *p;
  }

  void notify() {
    std::function<void(const AndroidBtState&)> sink;
    AndroidBtState st;
    {
      std::lock_guard<std::mutex> lk(mu_);
      sink = sink_;
      st = state_;
    }
    if (sink)
      sink(st);
  }

  std::unique_ptr<sdbus::IConnection> conn_;
  std::unique_ptr<sdbus::IProxy> om_;
  std::mutex proxy_mu_;
  std::map<std::string, std::unique_ptr<sdbus::IProxy>> proxies_;
  mutable std::mutex mu_;
  AndroidBtState state_;
  std::string adapter_path_;
  std::function<void(const AndroidBtState&)> sink_;
  // LE: each device's Device1 properties by object path, whether a scan is
  // on, and the characteristics with notifications on.
  std::map<std::string, PropMap> device_props_;
  // Device path -> why its link is going (on_disconnected), until reported.
  std::map<std::string, int> disconnect_reason_;
  bool le_scanning_ = false;
  std::set<std::string> notifying_;
  // Device paths this process connected, or is connecting (own_link).
  static constexpr std::size_t kMaxOpened = 64;
  std::set<std::string> opened_;
  std::uint64_t stop_token_ = 0;
  LeEvents le_;
  // What is heard of (listen, watch, widen). changes_ counts what was taken
  // in; last_cookie_ is the event thread's alone.
  static constexpr std::size_t kMaxWatched = 64;
  std::vector<sdbus::Slot> base_slots_;
  std::map<std::string, std::vector<sdbus::Slot>> watched_;
  std::vector<sdbus::Slot> wide_slots_;
  unsigned wide_ = 0;
  std::uint64_t changes_ = 0;
  std::uint64_t last_cookie_ = 0;
  // Pairing: the agent object, and the steps BlueZ is waiting on by id.
  std::mutex agent_mu_;
  std::unique_ptr<sdbus::IObject> agent_;
  std::map<long, PendingPairing> pairings_;
  long next_pairing_ = 1;
  // Peripheral role: the advertisements and GATT services a4l serves, by the
  // caller's id, and the remote requests waiting on the app.
  std::map<long, std::unique_ptr<sdbus::IObject>> advertisements_;
  std::map<long, std::unique_ptr<ServerApp>> servers_;
  std::map<long, PendingRequest> requests_;
  long next_request_ = 1;
};

#endif  // ACL_HAVE_SDBUS

}  // namespace

std::unique_ptr<IBtBackend> make_bt_backend() {
#if ACL_HAVE_SDBUS
  std::unique_ptr<sdbus::IConnection> conn;
  try {
    conn = sdbus::createSystemBusConnection();
  } catch (const sdbus::Error& e) {
    log::w(kTag, "no system bus ({}); bluetooth off (null backend)",
           e.getMessage());
    return std::make_unique<NullBackend>();
  }
  const char* env = std::getenv("ACL_BT_BACKEND");
  const std::string_view pref = env != nullptr ? env : "";
  if ((pref.empty() || pref == "bluez") && name_has_owner(*conn, "org.bluez")) {
    log::i(kTag, "bluetooth backend: bluez");
    return std::make_unique<BlueZBackend>(std::move(conn));
  }
  log::i(kTag, "no BlueZ on the bus; bluetooth off (null backend)");
#endif  // ACL_HAVE_SDBUS
  return std::make_unique<NullBackend>();
}

}  // namespace acl::bt
