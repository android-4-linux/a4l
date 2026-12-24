// SPDX-License-Identifier: Apache-2.0
// Provenance: the ModemManager D-Bus API reference
// (org.freedesktop.ModemManager1.Modem, .Modem.Modem3gpp, .Sim); sdbus-c++
// usage after jwinarske/sdbus-cpp-examples (Apache-2.0). No GPL-3.0 sources.
#include "svc/modem/modem_backend.h"

#include "acl_config.h"
#include "log/log.h"
#if ACL_HAVE_MODEM
#include "svc/bus_names.h"
#endif

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if ACL_HAVE_MODEM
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
  std::string ringing_number() override { return {}; }
  std::string sim_identifier() override { return {}; }
  void set_sms_sink(SmsSink) override {}
  std::vector<Sms> stored_sms(std::size_t) override { return {}; }
  SmsSent send_sms(const OutgoingSms&) override { return SmsSent::kNoModem; }
  void set_report_sink(std::function<void(const SmsReport&)>) override {}
};

#if ACL_HAVE_MODEM

constexpr const char* kService = "org.freedesktop.ModemManager1";
constexpr const char* kRoot = "/org/freedesktop/ModemManager1";
constexpr const char* kModem = "org.freedesktop.ModemManager1.Modem";
constexpr const char* k3gpp = "org.freedesktop.ModemManager1.Modem.Modem3gpp";
constexpr const char* kSim = "org.freedesktop.ModemManager1.Sim";
constexpr const char* kSms = "org.freedesktop.ModemManager1.Sms";
constexpr const char* kMessaging =
    "org.freedesktop.ModemManager1.Modem.Messaging";
constexpr const char* kVoice = "org.freedesktop.ModemManager1.Modem.Voice";
constexpr const char* kCall = "org.freedesktop.ModemManager1.Call";
// MMCallState.
constexpr std::int32_t kCallDialing = 1, kCallRingingOut = 2,
                       kCallRingingIn = 3, kCallActive = 4, kCallHeld = 5,
                       kCallWaiting = 6;
// A modem has a few calls at most.
constexpr std::size_t kMaxCalls = 16;
// MMSmsState and MMSmsPduType.
constexpr std::uint32_t kSmsReceiving = 2, kSmsReceived = 3;
constexpr std::uint32_t kPduDeliver = 1, kPduStatusReport = 3,
                        kPduCdmaDeliver = 32;
// Messages whose other parts have not come. More than this are not waited for.
constexpr std::size_t kMaxPending = 64;
// ModemManager answers from what it holds, so a longer wait means it is stuck.
constexpr std::chrono::seconds kTimeout{2};
// The network has to take each part of a message that is sent.
constexpr std::chrono::seconds kSendTimeout{120};
// Reports that came before the send they belong to had returned.
constexpr std::size_t kMaxEarlyReports = 16;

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

// Do two forms of a number, one perhaps without its country, end alike?
bool same_number(std::string_view a, std::string_view b) {
  const std::size_t n = std::min<std::size_t>({a.size(), b.size(), 7});
  return n > 0 && a.substr(a.size() - n) == b.substr(b.size() - n);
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
    conn_->addMatch(
        "type='signal',sender='org.freedesktop.ModemManager1',"
        "interface='org.freedesktop.ModemManager1.Modem.Voice',"
        "path_namespace='/org/freedesktop/ModemManager1'",
        [this](sdbus::Message) { refresh(); });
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

  // On a connection of its own, as send() below.
  std::string ringing_number() override {
    std::string path;
    {
      std::lock_guard<std::mutex> lk(mu_);
      path = ringing_path_;
    }
    if (path.empty())
      return {};
    try {
      const auto conn = sdbus::createSystemBusConnection();
      return property<std::string>(*conn, path, kCall, "Number").value_or("");
    } catch (const sdbus::Error&) {
      return {};
    }
  }

  std::string sim_identifier() override {
    std::string path;
    {
      std::lock_guard<std::mutex> lk(mu_);
      path = sim_path_;
    }
    if (path.empty())
      return {};
    try {
      const auto conn = sdbus::createSystemBusConnection();
      return property<std::string>(*conn, path, kSim, "SimIdentifier")
          .value_or("");
    } catch (const sdbus::Error&) {
      return {};
    }
  }

  void set_sms_sink(SmsSink sink) override {
    std::lock_guard<std::mutex> lk(mu_);
    sms_sink_ = std::move(sink);
  }

  void set_report_sink(std::function<void(const SmsReport&)> sink) override {
    std::lock_guard<std::mutex> lk(mu_);
    report_sink_ = std::move(sink);
  }

  std::vector<Sms> stored_sms(std::size_t limit) override {
    std::string modem;
    {
      std::lock_guard<std::mutex> lk(mu_);
      modem = modem_path_;
    }
    std::vector<Sms> held;
    if (modem.empty() || limit == 0)
      return held;
    try {
      const sdbus::ServiceName service{kService};
      const auto conn = sdbus::createSystemBusConnection();
      std::vector<sdbus::ObjectPath> paths;
      sdbus::createProxy(*conn, service, sdbus::ObjectPath{modem})
          ->callMethod("List")
          .onInterface(sdbus::InterfaceName{kMessaging})
          .withTimeout(kTimeout)
          .storeResultsTo(paths);
      for (const auto& path : paths) {
        if (held.size() >= limit)
          break;
        Props props;
        try {
          sdbus::createProxy(*conn, service, path)
              ->callMethod("GetAll")
              .onInterface(
                  sdbus::InterfaceName{"org.freedesktop.DBus.Properties"})
              .withTimeout(kTimeout)
              .withArguments(std::string{kSms})
              .storeResultsTo(props);
        } catch (const sdbus::Error&) {
          continue;  // deleted since it was listed
        }
        const auto type = get<std::uint32_t>(props, "PduType");
        if (get<std::uint32_t>(props, "State") != kSmsReceived ||
            (type != kPduDeliver && type != kPduCdmaDeliver))
          continue;
        Sms sms{get<std::string>(props, "Number"),
                get<std::string>(props, "Text"),
                get<std::string>(props, "Timestamp")};
        if (!sms.text.empty())
          held.push_back(std::move(sms));
      }
    } catch (const sdbus::Error& e) {
      log::w(kTag, "the modem's SMS could not be listed ({})", e.getName());
    }
    log::i(kTag, "the modem holds {} received SMS", held.size());
    return held;
  }

  SmsSent send_sms(const OutgoingSms& sms) override {
    std::string modem;
    {
      std::lock_guard<std::mutex> lk(mu_);
      modem = modem_path_;
      if (modem.empty())
        return SmsSent::kNoModem;
      if (sms.report_id != 0)
        ++sending_;
    }
    std::uint32_t reference = 0;
    const bool sent = send(modem, sms, reference);
    if (sms.report_id != 0)
      await_report(sms, sent, reference);
    return sent ? SmsSent::kSent : SmsSent::kFailed;
  }

 private:
  // On a connection of its own: a call that waits holds its connection, and
  // the modem's state and received messages come on the other.
  static bool send(const std::string& modem,
                   const OutgoingSms& sms,
                   std::uint32_t& reference) {
    const sdbus::ServiceName service{kService};
    const sdbus::InterfaceName messaging{kMessaging};
    sdbus::ObjectPath path;
    bool sent = false, keep = false;
    std::unique_ptr<sdbus::IConnection> conn;
    try {
      conn = sdbus::createSystemBusConnection();
      Props props{{"number", sdbus::Variant{sms.number}},
                  {"text", sdbus::Variant{sms.text}}};
      if (!sms.smsc.empty())
        props.emplace("smsc", sdbus::Variant{sms.smsc});
      if (sms.report_id != 0)
        props.emplace("delivery-report-request", sdbus::Variant{true});
      sdbus::createProxy(*conn, service, sdbus::ObjectPath{modem})
          ->callMethod("Create")
          .onInterface(messaging)
          .withTimeout(kSendTimeout)
          .withArguments(props)
          .storeResultsTo(path);
      auto message = sdbus::createProxy(*conn, service, path);
      message->callMethod("Send")
          .onInterface(sdbus::InterfaceName{kSms})
          .withTimeout(kSendTimeout);
      sent = true;
      log::i(kTag, "an SMS was sent");
      if (sms.report_id != 0)
        reference = sms_property<std::uint32_t>(*conn, path, "MessageReference")
                        .value_or(0);
    } catch (const sdbus::Error& e) {
      // Its name alone: the message of one can quote the number.
      const std::string name = e.getName();
      log::w(kTag, "an SMS was not sent ({})", name);
      // No answer: ModemManager may still be at it.
      keep = !name.starts_with("org.freedesktop.ModemManager1.Error");
    }
    // The one made here, which ModemManager would keep with its text.
    if (!path.empty() && (sent || !keep)) {
      try {
        sdbus::createProxy(*conn, service, sdbus::ObjectPath{modem})
            ->callMethod("Delete")
            .onInterface(messaging)
            .withTimeout(kTimeout)
            .withArguments(path);
      } catch (const sdbus::Error& e) {
        log::w(kTag, "a sent SMS was not removed from ModemManager ({})",
               e.getName());
      }
    }
    return sent;
  }

  // The send has returned: wait for its report, or pass on the one that was
  // faster.
  void await_report(const OutgoingSms& sms,
                    bool sent,
                    std::uint32_t reference) {
    std::vector<SmsReport> reports;
    std::function<void(const SmsReport&)> sink;
    {
      std::lock_guard<std::mutex> lk(mu_);
      --sending_;
      if (sent) {
        awaiting_[static_cast<std::uint8_t>(reference)] = {sms.report_id,
                                                           sms.number};
        for (auto it = early_.begin(); it != early_.end();) {
          if (match(*it)) {
            reports.push_back(std::move(*it));
            it = early_.erase(it);
          } else {
            ++it;
          }
        }
      }
      if (sending_ == 0)
        early_.clear();
      sink = report_sink_;
    }
    for (const SmsReport& r : reports) {
      if (sink)
        sink(r);
    }
  }

  // Is it on a message this app sent? Then it has that one's id, and that one
  // waits no more, unless the network is still trying. With mu_ held.
  bool match(SmsReport& report) {
    const auto it = awaiting_.find(report.reference);
    if (it == awaiting_.end() || !same_number(it->second.number, report.number))
      return false;
    report.id = it->second.id;
    if (report.status < 0x20 || report.status >= 0x40)
      awaiting_.erase(it);
    return true;
  }

  void on_report(const std::string& path) {
    const auto status =
        sms_property<std::uint32_t>(*conn_, path, "DeliveryState");
    const auto reference =
        sms_property<std::uint32_t>(*conn_, path, "MessageReference");
    if (!status || *status > 0xff || !reference)
      return;  // unknown, or one of CDMA's
    SmsReport report;
    report.status = static_cast<std::uint8_t>(*status);
    report.reference = static_cast<std::uint8_t>(*reference);
    report.number =
        sms_property<std::string>(*conn_, path, "Number").value_or("");
    report.time =
        sms_property<std::string>(*conn_, path, "Timestamp").value_or("");
    report.discharge =
        sms_property<std::string>(*conn_, path, "DischargeTimestamp")
            .value_or("");
    std::function<void(const SmsReport&)> sink;
    {
      std::lock_guard<std::mutex> lk(mu_);
      if (!match(report)) {
        if (sending_ > 0 && early_.size() < kMaxEarlyReports)
          early_.push_back(std::move(report));
        return;
      }
      sink = report_sink_;
    }
    log::i(kTag, "a report on a sent SMS came: status {}", report.status);
    if (sink)
      sink(report);
  }

  template <typename T>
  static std::optional<T> sms_property(sdbus::IConnection& conn,
                                       const std::string& path,
                                       const char* name) {
    return property<T>(conn, path, kSms, name);
  }

  template <typename T>
  static std::optional<T> property(sdbus::IConnection& conn,
                                   const std::string& path,
                                   const char* iface,
                                   const char* name) {
    try {
      sdbus::Variant v;
      sdbus::createProxy(conn, sdbus::ServiceName{kService},
                         sdbus::ObjectPath{path})
          ->callMethod("Get")
          .onInterface(sdbus::InterfaceName{"org.freedesktop.DBus.Properties"})
          .withTimeout(kTimeout)
          .withArguments(std::string{iface}, std::string{name})
          .storeResultsTo(v);
      return v.get<T>();
    } catch (const sdbus::Error&) {
      return std::nullopt;
    }
  }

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
      set_modem_path(path);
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
      ModemState s = to_android(m);
      if (const auto voice = ifaces.find(kVoice); voice != ifaces.end())
        s.call = read_calls(
            get<std::vector<sdbus::ObjectPath>>(voice->second, "Calls"));
      else
        read_calls({});
      return s;
    }
    set_modem_path({});
    read_calls({});
    return {};
  }

  // A call is an object of its own, as a SIM is. Its state alone is read here.
  Call read_calls(const std::vector<sdbus::ObjectPath>& paths) {
    Call all = Call::kIdle;
    std::string ringing;
    for (std::size_t i = 0; i < std::min(paths.size(), kMaxCalls); ++i) {
      switch (property<std::int32_t>(*conn_, paths[i], kCall, "State")
                  .value_or(0)) {
        case kCallRingingIn:
        case kCallWaiting:
          if (ringing.empty())
            ringing = paths[i];
          all = Call::kRinging;
          break;
        case kCallDialing:
        case kCallRingingOut:
        case kCallActive:
        case kCallHeld:
          if (all == Call::kIdle)
            all = Call::kOffhook;
          break;
        default:
          break;  // not started yet, or over
      }
    }
    std::lock_guard<std::mutex> lk(mu_);
    ringing_path_ = std::move(ringing);
    return all;
  }

  void set_modem_path(const std::string& path) {
    std::lock_guard<std::mutex> lk(mu_);
    modem_path_ = path;
    if (path.empty())
      sim_path_.clear();
  }

  // The SIM is an object of its own, which GetManagedObjects does not list.
  // Two properties by name: all of them would bring the IMSI and the ICCID.
  void read_sim(const sdbus::ObjectPath& path, MmModem& m) {
    {
      std::lock_guard<std::mutex> lk(mu_);
      sim_path_ =
          path.empty() || path == "/" ? std::string{} : std::string{path};
    }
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
    bool reports = false;
    {
      std::lock_guard<std::mutex> lk(mu_);
      sink = sms_sink_;
      reports = sending_ > 0 || !awaiting_.empty();
    }
    // A report is the sender's to have, whether or not it may read SMS; what
    // kind of message it is is all that is read to find out.
    if (reports && sms_property<std::uint32_t>(*conn_, path, "PduType") ==
                       kPduStatusReport) {
      on_report(path);
      return;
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
    log::i(kTag, "modem={} sim={} service={} type={} signal={}% call={}",
           s.present, static_cast<int>(s.sim), static_cast<int>(s.service),
           s.network_type, s.signal_percent, static_cast<int>(s.call));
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
  std::string modem_path_;
  std::string ringing_path_;
  std::string sim_path_;
  // Sent messages whose reports are to come, by their reference. The modem
  // counts references to 255 and starts again.
  struct Awaiting {
    std::int32_t id = 0;
    std::string number;
  };
  std::map<std::uint8_t, Awaiting> awaiting_;
  std::vector<SmsReport> early_;
  int sending_ = 0;  // those that asked for a report
  std::function<void(const SmsReport&)> report_sink_;
};

#endif  // ACL_HAVE_MODEM

}  // namespace

std::unique_ptr<IModemBackend> make_modem_backend() {
#if ACL_HAVE_MODEM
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
#endif  // ACL_HAVE_MODEM
  return std::make_unique<NullBackend>();
}

}  // namespace acl::modem
