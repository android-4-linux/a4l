// SPDX-License-Identifier: Apache-2.0
// Provenance: android.telephony.TelephonyManager and ServiceState public
// constants (AOSP android.jar stubs, Apache-2.0); host mapping from the
// ModemManager D-Bus API reference (org.freedesktop.ModemManager1). No GPL-3.0
// sources.
//
// svc/modem: the host's mobile modem, from ModemManager, as the state an app
// reads from TelephonyManager: is there a modem and a SIM, which operator, what
// kind of network, how strong the signal.
//
// A received SMS is passed on only to an app that may read it. Its number and
// text are the user's: never logged.
//
// What identifies the owner (the phone number, the IMEI, the SIM's IMSI and
// ICCID) is neither read nor logged here. An app needs a permission for those.
#ifndef ACL_SVC_MODEM_MODEM_BACKEND_H
#define ACL_SVC_MODEM_MODEM_BACKEND_H

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace acl::modem {

// TelephonyManager.SIM_STATE_*.
enum class Sim : int {
  kUnknown = 0,
  kAbsent = 1,
  kPinRequired = 2,
  kPukRequired = 3,
  kNetworkLocked = 4,
  kReady = 5,
  kNotReady = 6,
  kPermDisabled = 7,
};

// ServiceState.STATE_*.
enum class Service : int {
  kInService = 0,
  kOutOfService = 1,
  kEmergencyOnly = 2,
  kPowerOff = 3,
};

// TelephonyManager.DATA_*.
enum class Data : int {
  kDisconnected = 0,
  kConnecting = 1,
  kConnected = 2,
  kDisconnecting = 4,
};

// TelephonyManager.CALL_STATE_*, of all calls together: one that rings comes
// before one that is made or goes on, as Android has it.
enum class Call : int { kIdle = 0, kRinging = 1, kOffhook = 2 };

// The defaults are a host with no modem.
struct ModemState {
  bool present = false;
  Sim sim = Sim::kAbsent;
  Service service = Service::kOutOfService;
  bool roaming = false;
  int network_type = 0;  // TelephonyManager.NETWORK_TYPE_*
  int signal_percent = 0;
  Data data = Data::kDisconnected;
  Call call = Call::kIdle;
  std::string network_operator;  // MCC and MNC, "310260"; empty when unknown
  std::string network_operator_name;
  std::string sim_operator;  // the SIM's own, which roaming does not change
  std::string sim_operator_name;

  bool operator==(const ModemState&) const noexcept = default;
};

// What ModemManager says of one modem, as it says it.
struct MmModem {
  std::int32_t state = 0;           // MMModemState
  std::uint32_t failed_reason = 0;  // MMModemStateFailedReason
  std::uint32_t lock = 0;           // MMModemLock
  std::uint32_t access = 0;         // MMModemAccessTechnology, a bitmask
  std::uint32_t registration = 0;   // MMModem3gppRegistrationState
  std::uint32_t signal = 0;         // percent
  bool has_sim = false;
  std::string operator_code, operator_name;
  std::string sim_operator_code, sim_operator_name;
};

// The Android state of it. Nothing of D-Bus: the unit tests call it.
ModemState to_android(const MmModem& m);

// A received SMS, as ModemManager put it together from its parts.
struct Sms {
  std::string number;  // the sender's: a phone number or a name
  std::string text;
  std::string time;  // when the network took it, ISO 8601
};

struct SmsSink {
  // Asked before a message is read. False leaves it unread.
  std::function<bool()> wanted;
  std::function<void(const Sms&)> deliver;
};

// An SMS to send. ModemManager cuts a long text into parts itself.
struct OutgoingSms {
  std::string number;
  std::string text;
  std::string smsc;  // the service center, or "" for the SIM's
  // Not 0: the network is asked for a report on the delivery, which comes to
  // the report sink with this id.
  std::int32_t report_id = 0;
};

enum class SmsSent { kSent = 0, kFailed = 1, kNoModem = 2 };

// The network's report on a sent SMS; for one in parts, on its last.
struct SmsReport {
  std::int32_t id = 0;
  std::string number;
  std::string time;       // when the network took the message, ISO 8601
  std::string discharge;  // when it was delivered or given up, or last tried
  std::uint8_t reference = 0;
  std::uint8_t status = 0;  // TP-Status, 3GPP TS 23.040 9.2.3.15
};

class IModemBackend {
 public:
  virtual ~IModemBackend() = default;
  virtual const char* name() const noexcept = 0;
  // The last known state; does not wait for ModemManager.
  virtual ModemState snapshot() const = 0;
  // Called on the backend's own thread when the state changes. One sink; an
  // empty one takes it back.
  virtual void set_sink(std::function<void(const ModemState&)> on_change) = 0;
  // The number of the call that rings, "" where there is none or it is
  // withheld. Read when asked for and not kept, as it is private: the caller
  // has made sure that the app may have it.
  virtual std::string ringing_number() = 0;
  // The SIM's ICCID, "" where there is no SIM or it is locked. Read when asked
  // for and not kept, as it is private: the caller has made sure that the app
  // may have it.
  virtual std::string sim_identifier() = 0;
  // Messages that arrive from now on, on the backend's own thread. Those the
  // modem already holds are not given, and none is deleted from it.
  virtual void set_sms_sink(SmsSink sink) = 0;
  // The received messages the modem holds, whole ones with text, in the order
  // ModemManager lists them; the first `limit` of them. Asks ModemManager and
  // waits, on a connection of its own. None is deleted. The caller has made
  // sure that the app may read SMS.
  virtual std::vector<Sms> stored_sms(std::size_t limit) = 0;
  // Sends and waits for the network to take the message, which can be minutes.
  // Not tried again after a failure: a message that timed out may have gone.
  // The caller has made sure that the app may send.
  virtual SmsSent send_sms(const OutgoingSms& sms) = 0;
  // Reports, on the backend's own thread or on send_sms's.
  virtual void set_report_sink(std::function<void(const SmsReport&)> sink) = 0;
};

// ModemManager when the system bus has it, or one that reports no modem.
// ACL_MODEM_BACKEND=null leaves ModemManager alone. Never null.
std::unique_ptr<IModemBackend> make_modem_backend();

}  // namespace acl::modem

#endif  // ACL_SVC_MODEM_MODEM_BACKEND_H
