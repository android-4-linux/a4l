// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test. No GPL-3.0 sources.
//
// ModemManager's account of a modem as Android's: svc/modem's to_android.
#include "svc/modem/modem_backend.h"

#include <catch2/catch_test_macros.hpp>

using acl::modem::Data;
using acl::modem::MmModem;
using acl::modem::ModemState;
using acl::modem::Service;
using acl::modem::Sim;
using acl::modem::to_android;

namespace {

// On its home network, on LTE, with a SIM that needs no PIN.
MmModem home() {
  MmModem m;
  m.state = 8;
  m.lock = 1;
  m.access = 1u << 14;
  m.registration = 1;
  m.signal = 70;
  m.has_sim = true;
  m.operator_code = "00101";
  m.operator_name = "Test Network";
  m.sim_operator_code = "00102";
  m.sim_operator_name = "Test SIM";
  return m;
}

}  // namespace

TEST_CASE("no modem is the default", "[modem]") {
  const ModemState s;
  CHECK_FALSE(s.present);
  CHECK(s.sim == Sim::kAbsent);
  CHECK(s.service == Service::kOutOfService);
}

TEST_CASE("a modem on its home network", "[modem]") {
  const ModemState s = to_android(home());
  CHECK(s.present);
  CHECK(s.sim == Sim::kReady);
  CHECK(s.service == Service::kInService);
  CHECK_FALSE(s.roaming);
  CHECK(s.network_type == 13);
  CHECK(s.signal_percent == 70);
  CHECK(s.network_operator == "00101");
  CHECK(s.network_operator_name == "Test Network");
  CHECK(s.sim_operator == "00102");
  CHECK(s.sim_operator_name == "Test SIM");
}

TEST_CASE("registration says service and roaming", "[modem]") {
  MmModem m = home();
  for (const std::uint32_t r : {5u, 7u, 10u}) {
    m.registration = r;
    CHECK(to_android(m).service == Service::kInService);
    CHECK(to_android(m).roaming);
  }
  for (const std::uint32_t r : {6u, 9u}) {
    m.registration = r;
    CHECK(to_android(m).service == Service::kInService);
    CHECK_FALSE(to_android(m).roaming);
  }
  // Searching, denied, unknown, and one this does not know: no network, and
  // nothing left over from the last one.
  for (const std::uint32_t r : {0u, 2u, 3u, 4u, 11u, 99u}) {
    m.registration = r;
    const ModemState s = to_android(m);
    CHECK(s.service == Service::kOutOfService);
    CHECK(s.network_type == 0);
    CHECK(s.signal_percent == 0);
    CHECK(s.network_operator.empty());
    CHECK(s.sim_operator == "00102");
  }
  m.registration = 8;
  CHECK(to_android(m).service == Service::kEmergencyOnly);
}

TEST_CASE("a modem that is turned off", "[modem]") {
  MmModem m = home();
  for (const int state : {3, 4}) {
    m.state = state;
    CHECK(to_android(m).service == Service::kPowerOff);
    CHECK(to_android(m).signal_percent == 0);
    CHECK(to_android(m).sim == Sim::kReady);
  }
}

TEST_CASE("the SIM's state", "[modem]") {
  MmModem m = home();
  const auto with_lock = [&m](std::uint32_t lock) {
    m.lock = lock;
    return to_android(m).sim;
  };
  CHECK(with_lock(0) == Sim::kNotReady);
  CHECK(with_lock(2) == Sim::kPinRequired);
  CHECK(with_lock(3) == Sim::kReady);
  CHECK(with_lock(4) == Sim::kPukRequired);
  CHECK(with_lock(5) == Sim::kReady);
  CHECK(with_lock(8) == Sim::kNetworkLocked);
  m.has_sim = false;
  CHECK(with_lock(1) == Sim::kAbsent);
  // A modem with no SIM fails to start, and says why.
  m.state = -1;
  m.failed_reason = 2;
  CHECK(to_android(m).sim == Sim::kAbsent);
  m.failed_reason = 3;
  CHECK(to_android(m).sim == Sim::kPermDisabled);
  m.failed_reason = 1;
  CHECK(to_android(m).sim == Sim::kUnknown);
}

TEST_CASE("the network type is the newest in use", "[modem]") {
  MmModem m = home();
  const auto type = [&m](std::uint32_t access) {
    m.access = access;
    return to_android(m).network_type;
  };
  CHECK(type(0) == 0);
  CHECK(type(1u << 1) == 16);
  CHECK(type((1u << 5) | (1u << 6)) == 8);
  CHECK(type(1u << 15) == 20);
  CHECK(type((1u << 14) | (1u << 15)) == 13);
  CHECK(type(1u << 16) == 13);
  m.signal = 400;
  CHECK(to_android(m).signal_percent == 100);
}

TEST_CASE("the data connection follows the modem's state", "[modem]") {
  MmModem m = home();
  CHECK(to_android(m).data == Data::kDisconnected);
  m.state = 9;
  CHECK(to_android(m).data == Data::kDisconnecting);
  m.state = 10;
  CHECK(to_android(m).data == Data::kConnecting);
  m.state = 11;
  CHECK(to_android(m).data == Data::kConnected);
  m.registration = 2;  // searching: no network, so no connection
  CHECK(to_android(m).data == Data::kDisconnected);
}
