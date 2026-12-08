// SPDX-License-Identifier: Apache-2.0
// Provenance: original test helper; sdbus-c++ usage after upower_stub_main.cpp.
// No GPL-3.0 sources.
//
// A stand-in systemd-networkd that never answers, for run_net_timeout_test.py:
// it owns org.freedesktop.network1 on the bus named by DBUS_SYSTEM_BUS_ADDRESS
// and does not process its messages, so every call to it waits for the caller's
// timeout. The SA8155P's own systemd-networkd behaves so.
#include <sdbus-c++/sdbus-c++.h>

#include <unistd.h>
#include <cstdio>

int main() {
  auto conn = sdbus::createSystemBusConnection(
      sdbus::ServiceName{"org.freedesktop.network1"});
  std::printf("STUB: ready\n");
  std::fflush(stdout);
  for (;;) {
    ::pause();
  }
}
