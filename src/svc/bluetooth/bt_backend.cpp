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

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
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
// rebuilt on InterfacesAdded/ Removed and the adapter's PropertiesChanged.
// Synchronous Android reads answer off the cache; only mutations (Powered /
// StartDiscovery / StopDiscovery) call BlueZ.
class BlueZBackend : public IBtBackend {
 public:
  explicit BlueZBackend(std::unique_ptr<sdbus::IConnection> conn)
      : conn_(std::move(conn)) {
    om_ = sdbus::createProxy(*conn_, sdbus::ServiceName{"org.bluez"},
                             sdbus::ObjectPath{"/"});
    om_->uponSignal("InterfacesAdded")
        .onInterface(sdbus::InterfaceName{"org.freedesktop.DBus.ObjectManager"})
        .call([this](const sdbus::ObjectPath& path, const IfaceMap& ifaces) {
          rebuild();
          if (ifaces.count(kDevice) != 0)
            report_advert(path);  // a device first heard
        });
    om_->uponSignal("InterfacesRemoved")
        .onInterface(sdbus::InterfaceName{"org.freedesktop.DBus.ObjectManager"})
        .call([this](const sdbus::ObjectPath&,
                     const std::vector<std::string>&) { rebuild(); });
    // Every property change of BlueZ's objects, in one match: the adapter's,
    // each device's (a scan result, a link coming up or going) and each
    // characteristic's (a notification).
    conn_->addMatch(
        "type='signal',sender='org.bluez',"
        "interface='org.freedesktop.DBus.Properties',"
        "member='PropertiesChanged'",
        [this](sdbus::Message msg) { on_properties_changed(msg); });
    rebuild();
    conn_->enterEventLoopAsync();
  }
  ~BlueZBackend() override {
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
  bool start_discovery() override {
    return with_adapter([](sdbus::IProxy& a) {
      a.callMethod("StartDiscovery")
          .onInterface(sdbus::InterfaceName{"org.bluez.Adapter1"});
    });
  }
  bool stop_discovery() override {
    return with_adapter([](sdbus::IProxy& a) {
      a.callMethod("StopDiscovery")
          .onInterface(sdbus::InterfaceName{"org.bluez.Adapter1"});
    });
  }

  bool connect_device(const std::string& address) override {
    return with_device(address, [](sdbus::IProxy& d) {
      d.callMethod("Connect").onInterface(
          sdbus::InterfaceName{"org.bluez.Device1"});
    });
  }
  bool disconnect_device(const std::string& address) override {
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
    if (!ok)
      return false;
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
    return with_adapter([](sdbus::IProxy& a) {
      a.callMethod("StopDiscovery")
          .onInterface(sdbus::InterfaceName{"org.bluez.Adapter1"});
    });
  }

  bool gatt_connect(const std::string& address) override {
    const std::string path = device_path(address);
    if (path.empty())
      return false;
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
      return false;
    }
  }

  bool gatt_disconnect(const std::string& address) override {
    const std::string path = device_path(address);
    if (path.empty())
      return false;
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
    std::string path;
    {
      std::lock_guard<std::mutex> lk(mu_);
      for (const BtDevice& d : state_.devices)
        if (d.address == address) {
          path = d.path;
          break;
        }
    }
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
    }

    {
      std::lock_guard<std::mutex> lk(mu_);
      state_ = st;
      if (!adapter_path.empty())
        adapter_path_ = adapter_path;
      device_props_ = std::move(device_props);
    }
    notify();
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
      PropMap& props = device_props_[path];
      for (const auto& [k, v] : changed)
        props[k] = v;
      for (const std::string& k : invalidated)
        props.erase(k);
      scanning = le_scanning_;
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
    }
    if (!address.empty() && le.link)
      le.link(address, connected, resolved);
  }

  LeEvents le_events() {
    std::lock_guard<std::mutex> lk(mu_);
    return le_;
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
  bool le_scanning_ = false;
  std::set<std::string> notifying_;
  LeEvents le_;
  // Pairing: the agent object, and the steps BlueZ is waiting on by id.
  std::mutex agent_mu_;
  std::unique_ptr<sdbus::IObject> agent_;
  std::map<long, PendingPairing> pairings_;
  long next_pairing_ = 1;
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
