// SPDX-License-Identifier: Apache-2.0
// Provenance: original test helper; sdbus-c++ usage after upower_stub_main.cpp
// and notify_stub_main.cpp. No GPL-3.0 sources.
//
// A stand-in systemd-networkd on the bus named by DBUS_SYSTEM_BUS_ADDRESS.
//
// With no argument it never answers, for run_net_timeout_test.py: it owns
// org.freedesktop.network1 and does not process its messages, so every call to
// it waits for the caller's timeout. The SA8155P's own systemd-networkd behaves
// so.
//
// With --answer, for run_net_changes_test.py, it answers what a4l asks, with no
// network at first. Each line on its standard input names the interface the
// host is online through, or "off", and is told on the bus as a change.
#include <sdbus-c++/sdbus-c++.h>

#include <unistd.h>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace {

using Link = sdbus::Struct<std::int32_t, std::string, sdbus::ObjectPath>;

int answer(sdbus::IConnection& conn) {
  const sdbus::InterfaceName iface{"org.freedesktop.network1.Manager"};
  std::mutex m;
  std::string online = "off";
  auto object =
      sdbus::createObject(conn, sdbus::ObjectPath{"/org/freedesktop/network1"});
  const auto state = [&] {
    const std::lock_guard<std::mutex> lk(m);
    return std::string{online == "off" ? "no-carrier" : "routable"};
  };
  object
      ->addVTable(
          sdbus::registerProperty("OperationalState").withGetter(state),
          sdbus::registerMethod("ListLinks").implementedAs([&] {
            const std::lock_guard<std::mutex> lk(m);
            const sdbus::ObjectPath path{"/org/freedesktop/network1/link/_32"};
            std::vector<Link> links;
            if (online != "off")
              links.emplace_back(2, online, path);
            return links;
          }))
      .forInterface(iface);
  conn.enterEventLoopAsync();
  std::printf("STUB: ready\n");
  std::fflush(stdout);
  for (std::string line; std::getline(std::cin, line);) {
    {
      const std::lock_guard<std::mutex> lk(m);
      online = line;
    }
    object->emitPropertiesChangedSignal(
        iface, {sdbus::PropertyName{"OperationalState"}});
  }
  conn.leaveEventLoop();
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  auto conn = sdbus::createSystemBusConnection(
      sdbus::ServiceName{"org.freedesktop.network1"});
  if (argc == 2 && std::string_view{argv[1]} == "--answer")
    return answer(*conn);
  std::printf("STUB: ready\n");
  std::fflush(stdout);
  for (;;) {
    ::pause();
  }
}
