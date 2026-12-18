// SPDX-License-Identifier: Apache-2.0
// Provenance: the ModemManager D-Bus API reference
// (org.freedesktop.ModemManager1.Modem, .Modem.Modem3gpp, .Sim); sdbus-c++
// usage after jwinarske/sdbus-cpp-examples (Apache-2.0). No GPL-3.0 sources.
#include "svc/modem/modem_backend.h"

#include "acl_config.h"
#include "log/log.h"
#if ACL_HAVE_SDBUS
#include "svc/bus_names.h"
#endif

#include <chrono>
#include <cstdlib>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if ACL_HAVE_SDBUS
#include <sdbus-c++/sdbus-c++.h>
#endif

namespace acl::modem {
namespace {

constexpr std::string_view kTag = "svc.modem";

class NullBackend : public IModemBackend {
 public:
  const char* name() const noexcept override { return "null"; }
  ModemState snapshot() const override { return {}; }
  void set_sink(std::function<void(const ModemState&)>) override {}
  void set_sms_sink(SmsSink) override {}
};

#if ACL_HAVE_SDBUS

constexpr const char* kService = "org.freedesktop.ModemManager1";
constexpr const char* kRoot = "/org/freedesktop/ModemManager1";
constexpr const char* kModem = "org.freedesktop.ModemManager1.Modem";
constexpr const char* k3gpp = "org.freedesktop.ModemManager1.Modem.Modem3gpp";
constexpr const char* kSim = "org.freedesktop.ModemManager1.Sim";
constexpr const char* kSms = "org.freedesktop.ModemManager1.Sms";
// MMSmsState and MMSmsPduType.
constexpr std::uint32_t kSmsReceiving = 2, kSmsReceived = 3;
constexpr std::uint32_t kPduDeliver = 1, kPduCdmaDeliver = 32;
// Messages whose other parts have not come. More than this are not waited for.
constexpr std::size_t kMaxPending = 64;
// ModemManager answers from what it holds, so a longer wait means it is stuck.
constexpr std::chrono::seconds kTimeout{2};

using Props = std::map<std::string, sdbus::Variant>;
using Objects = std::map<sdbus::ObjectPath, std::map<std::string, Props>>;

// The property, or `or_else` where it is absent or of another type.
template <typename T>
T get(const Props& props, const char* name, T or_else = {}) {
  const auto it = props.find(name);
  if (it == props.end())
    return or_else;
  try {
    return it->second.get<T>();
  } catch (const sdbus::Error&) {
    return or_else;
  }
}

// Keeps the state of the first modem. Read again whenever ModemManager says
// something of it changed, on the connection's own thread; an app's read is
// answered from what is kept.
class ModemManagerBackend : public IModemBackend {
 public:
  explicit ModemManagerBackend(std::unique_ptr<sdbus::IConnection> conn)
      : conn_(std::move(conn)) {
    om_ = sdbus::createProxy(*conn_, sdbus::ServiceName{kService},
                             sdbus::ObjectPath{kRoot});
    const sdbus::InterfaceName objects{"org.freedesktop.DBus.ObjectManager"};
    om_->uponSignal("InterfacesAdded")
        .onInterface(objects)
        .call([this](const sdbus::ObjectPath&,
                     const std::map<std::string, Props>&) { refresh(); });
    om_->uponSignal("InterfacesRemoved")
        .onInterface(objects)
        .call([this](const sdbus::ObjectPath&,
                     const std::vector<std::string>&) { refresh(); });
    conn_->addMatch(
        "type='signal',sender='org.freedesktop.ModemManager1',"
        "interface='org.freedesktop.DBus.Properties',"
        "member='PropertiesChanged',"
        "path_namespace='/org/freedesktop/ModemManager1'",
        [this](sdbus::Message msg) {
          const std::string path = msg.getPath();
          if (path.find("/SMS/") == std::string::npos)
            refresh();
          else if (pending_.contains(path))
            on_sms(path);
        });
    conn_->addMatch(
        "type='signal',sender='org.freedesktop.ModemManager1',"
        "interface='org.freedesktop.ModemManager1.Modem.Messaging',"
        "path_namespace='/org/freedesktop/ModemManager1'",
        [this](sdbus::Message msg) {
          const std::string_view member = msg.getMemberName();
          sdbus::ObjectPath path;
          if (member == "Added") {
            bool received = false;  // false: one that this host made to send
            msg >> path >> received;
            if (received)
              on_sms(path);
          } else if (member == "Deleted") {
            msg >> path;
            pending_.erase(path);
          }
        });
    // ModemManager stopped, or started again.
    conn_->addMatch(
        "type='signal',sender='org.freedesktop.DBus',"
        "interface='org.freedesktop.DBus',member='NameOwnerChanged',"
        "arg0='org.freedesktop.ModemManager1'",
        [this](sdbus::Message msg) {
          std::string name, before, after;
          msg >> name >> before >> after;
          pending_.clear();
          if (after.empty())
            publish({});
          else
            refresh();
        });
    refresh();
    conn_->enterEventLoopAsync();
  }
  ~ModemManagerBackend() override {
    try {
      conn_->leaveEventLoop();
    } catch (...) {
    }
  }

  const char* name() const noexcept override { return "modemmanager"; }

  ModemState snapshot() const override {
    std::lock_guard<std::mutex> lk(mu_);
    return state_;
  }

  void set_sink(std::function<void(const ModemState&)> on_change) override {
    std::lock_guard<std::mutex> lk(mu_);
    sink_ = std::move(on_change);
  }

  void set_sms_sink(SmsSink sink) override {
    std::lock_guard<std::mutex> lk(mu_);
    sms_sink_ = std::move(sink);
  }

 private:
  void refresh() {
    try {
      publish(read());
    } catch (const sdbus::Error& e) {
      log::w(kTag, "ModemManager read failed ({}); no modem", e.getMessage());
      publish({});
    }
  }

  ModemState read() {
    Objects objects;
    om_->callMethod("GetManagedObjects")
        .onInterface(sdbus::InterfaceName{"org.freedesktop.DBus.ObjectManager"})
        .withTimeout(kTimeout)
        .storeResultsTo(objects);
    for (const auto& [path, ifaces] : objects) {
      const auto modem = ifaces.find(kModem);
      if (modem == ifaces.end())
        continue;
      MmModem m;
      m.state = get<std::int32_t>(modem->second, "State");
      m.failed_reason = get<std::uint32_t>(modem->second, "StateFailedReason");
      m.lock = get<std::uint32_t>(modem->second, "UnlockRequired");
      m.access = get<std::uint32_t>(modem->second, "AccessTechnologies");
      m.signal = std::get<0>(get<sdbus::Struct<std::uint32_t, bool>>(
          modem->second, "SignalQuality"));
      if (const auto net = ifaces.find(k3gpp); net != ifaces.end()) {
        m.registration = get<std::uint32_t>(net->second, "RegistrationState");
        m.operator_code = get<std::string>(net->second, "OperatorCode");
        m.operator_name = get<std::string>(net->second, "OperatorName");
      }
      read_sim(get<sdbus::ObjectPath>(modem->second, "Sim"), m);
      return to_android(m);
    }
    return {};
  }

  // The SIM is an object of its own, which GetManagedObjects does not list.
  // Two properties by name: all of them would bring the IMSI and the ICCID.
  void read_sim(const sdbus::ObjectPath& path, MmModem& m) {
    if (path.empty() || path == "/")
      return;
    m.has_sim = true;
    auto sim = sdbus::createProxy(*conn_, sdbus::ServiceName{kService}, path);
    const auto read = [&sim](const char* name) -> std::string {
      try {
        sdbus::Variant v;
        sim->callMethod("Get")
            .onInterface(
                sdbus::InterfaceName{"org.freedesktop.DBus.Properties"})
            .withTimeout(kTimeout)
            .withArguments(std::string{kSim}, std::string{name})
            .storeResultsTo(v);
        return v.get<std::string>();
      } catch (const sdbus::Error&) {
        return {};  // a SIM that waits for its PIN has none to give
      }
    };
    m.sim_operator_code = read("OperatorIdentifier");
    m.sim_operator_name = read("OperatorName");
  }

  // A message came, or another part of one that is waited for. It is announced
  // with its first part, so it may not be complete.
  void on_sms(const std::string& path) {
    SmsSink sink;
    {
      std::lock_guard<std::mutex> lk(mu_);
      sink = sms_sink_;
    }
    if (!sink.deliver)
      return;
    if (!sink.wanted()) {
      pending_.erase(path);
      log::i(kTag, "an SMS came; the app may not read it");
      return;
    }
    Props props;
    try {
      sdbus::createProxy(*conn_, sdbus::ServiceName{kService},
                         sdbus::ObjectPath{path})
          ->callMethod("GetAll")
          .onInterface(sdbus::InterfaceName{"org.freedesktop.DBus.Properties"})
          .withTimeout(kTimeout)
          .withArguments(std::string{kSms})
          .storeResultsTo(props);
    } catch (const sdbus::Error& e) {
      pending_.erase(path);
      log::w(kTag, "an SMS could not be read ({})", e.getName());
      return;
    }
    const auto state = get<std::uint32_t>(props, "State");
    if (state == kSmsReceiving) {
      if (pending_.size() < kMaxPending)
        pending_.insert(path);
      return;
    }
    pending_.erase(path);
    const auto type = get<std::uint32_t>(props, "PduType");
    if (state != kSmsReceived ||
        (type != kPduDeliver && type != kPduCdmaDeliver))
      return;  // a report on one that was sent, or one that is stored
    Sms sms{get<std::string>(props, "Number"), get<std::string>(props, "Text"),
            get<std::string>(props, "Timestamp")};
    if (sms.text.empty()) {
      log::i(kTag, "an SMS came with data and no text; not passed on");
      return;
    }
    log::i(kTag, "an SMS came");
    sink.deliver(sms);
  }

  void publish(const ModemState& s) {
    std::function<void(const ModemState&)> sink;
    {
      std::lock_guard<std::mutex> lk(mu_);
      if (s == state_)
        return;
      state_ = s;
      sink = sink_;
    }
    log::i(kTag, "modem={} sim={} service={} type={} signal={}%", s.present,
           static_cast<int>(s.sim), static_cast<int>(s.service), s.network_type,
           s.signal_percent);
    if (sink)
      sink(s);
  }

  std::unique_ptr<sdbus::IConnection> conn_;
  std::unique_ptr<sdbus::IProxy> om_;
  mutable std::mutex mu_;
  ModemState state_;
  std::function<void(const ModemState&)> sink_;
  SmsSink sms_sink_;
  std::set<std::string> pending_;  // the connection's thread only
};

#endif  // ACL_HAVE_SDBUS

}  // namespace

std::unique_ptr<IModemBackend> make_modem_backend() {
#if ACL_HAVE_SDBUS
  const char* env = std::getenv("ACL_MODEM_BACKEND");
  const std::string_view pref = env != nullptr ? env : "";
  if (pref == "null")
    return std::make_unique<NullBackend>();
  try {
    auto conn = sdbus::createSystemBusConnection();
    if (svc::bus_name_available(*conn, kService)) {
      log::i(kTag, "modem backend: modemmanager");
      return std::make_unique<ModemManagerBackend>(std::move(conn));
    }
    log::i(kTag, "no ModemManager on the bus; no modem");
  } catch (const sdbus::Error& e) {
    log::w(kTag, "no system bus ({}); no modem", e.getMessage());
  }
#endif  // ACL_HAVE_SDBUS
  return std::make_unique<NullBackend>();
}

}  // namespace acl::modem
