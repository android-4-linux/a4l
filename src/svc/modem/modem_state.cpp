// SPDX-License-Identifier: Apache-2.0
// Provenance: the ModemManager D-Bus API reference's enumerations and
// android.telephony.TelephonyManager's public constants (AOSP android.jar
// stubs, Apache-2.0). No GPL-3.0 sources.
#include "svc/modem/modem_backend.h"

#include <algorithm>

namespace acl::modem {
namespace {

// MMModemState.
constexpr int kFailed = -1, kLocked = 2, kDisabled = 3, kEnabling = 5;

Sim sim_of(const MmModem& m) {
  if (m.state == kFailed) {
    switch (m.failed_reason) {  // MMModemStateFailedReason
      case 2:                   // sim-missing
      case 5:                   // esim-without-profiles
        return Sim::kAbsent;
      case 3:  // sim-error
        return Sim::kPermDisabled;
      default:
        return Sim::kUnknown;
    }
  }
  if (!m.has_sim)
    return Sim::kAbsent;
  switch (m.lock) {  // MMModemLock
    case 1:          // none
    case 3:          // sim-pin2: for a few of the SIM's settings, not for use
    case 5:          // sim-puk2
      return Sim::kReady;
    case 2:
      return Sim::kPinRequired;
    case 4:
      return Sim::kPukRequired;
    case 0:  // not known yet
      return m.state == kLocked ? Sim::kUnknown : Sim::kNotReady;
    default:  // the modem is tied to a network, a provider or a phone
      return Sim::kNetworkLocked;
  }
}

Data data_of(std::int32_t state) {
  switch (state) {  // MMModemState
    case 9:
      return Data::kDisconnecting;
    case 10:
      return Data::kConnecting;
    case 11:
      return Data::kConnected;
    default:
      return Data::kDisconnected;
  }
}

// The newest of the access technologies in use, as NETWORK_TYPE_*. With LTE
// and 5G both, the phone is on LTE with 5G beside it, which Android calls LTE.
int network_type_of(std::uint32_t access) {
  constexpr struct {
    int bit, type;
  } kTypes[] = {
      {14, 13},  // LTE
      {16, 13},  // LTE-M
      {17, 13},  // NB-IoT
      {15, 20},  // 5GNR
      {9, 15},   // HSPA+
      {8, 10},   // HSPA
      {7, 9},    // HSUPA
      {6, 8},    // HSDPA
      {5, 3},    // UMTS
      {13, 12},  // EVDO B
      {12, 6},   // EVDO A
      {11, 5},   // EVDO 0
      {10, 7},   // 1xRTT
      {4, 2},    // EDGE
      {3, 1},    // GPRS
      {2, 16},   // GSM compact
      {1, 16},   // GSM
  };
  for (const auto& t : kTypes)
    if ((access & (1u << t.bit)) != 0)
      return t.type;
  return 0;
}

}  // namespace

ModemState to_android(const MmModem& m) {
  ModemState s;
  s.present = true;
  s.sim = sim_of(m);
  s.sim_operator = m.sim_operator_code;
  s.sim_operator_name = m.sim_operator_name;
  if (m.state >= kDisabled && m.state < kEnabling) {  // disabled, disabling
    s.service = Service::kPowerOff;
    return s;
  }
  switch (m.registration) {  // MMModem3gppRegistrationState
    case 5:                  // roaming
    case 7:                  // roaming, SMS only
    case 10:                 // roaming, calls on the older network
      s.roaming = true;
      [[fallthrough]];
    case 1:  // home, and the same two
    case 6:
    case 9:
      s.service = Service::kInService;
      break;
    case 8:
      s.service = Service::kEmergencyOnly;
      return s;
    default:
      return s;
  }
  s.network_type = network_type_of(m.access);
  s.signal_percent = static_cast<int>(std::min<std::uint32_t>(m.signal, 100));
  s.data = data_of(m.state);
  s.network_operator = m.operator_code;
  s.network_operator_name = m.operator_name;
  return s;
}

}  // namespace acl::modem
