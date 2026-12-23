// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design (#669, broker and activation). D-Bus
// specification; sdbus-c++ 2.x IConnection. No GPL-3.0 sources.
#include "broker/bus_name.h"

#include "acl_config.h"
#include "log/log.h"

#if ACL_HAVE_SDBUS
#include <sdbus-c++/sdbus-c++.h>

#include <chrono>
#include <cstdint>
#include <string>
#endif

namespace acl::broker {

namespace {
constexpr const char* kTag = "acl.broker";
}  // namespace

#if ACL_HAVE_SDBUS

namespace {

class Held final : public BusName {
 public:
  explicit Held(std::unique_ptr<sdbus::IConnection> conn)
      : conn_(std::move(conn)) {}

  void add_poll(std::vector<pollfd>& fds) const override {
    const auto data = conn_->getEventLoopPollData();
    fds.push_back({data.fd, data.events, 0});
    fds.push_back({data.eventFd, POLLIN, 0});
  }

  bool process() override {
    try {
      // Every message that waits; the count bounds a peer that floods.
      for (int n = 0; n < 64 && conn_->processPendingEvent(); ++n) {
      }
      return true;
    } catch (const sdbus::Error& e) {
      log::w(kTag, "the session bus is gone: {}", e.getMessage());
      return false;
    }
  }

 private:
  std::unique_ptr<sdbus::IConnection> conn_;
};

}  // namespace

std::unique_ptr<BusName> BusName::take() {
  try {
    auto conn = sdbus::createSessionBusConnection();
    conn->requestName(sdbus::ServiceName{std::string(kBusName)});
    log::i(kTag, "has the bus name {}", kBusName);
    return std::make_unique<Held>(std::move(conn));
  } catch (const sdbus::Error& e) {
    log::i(kTag, "without the bus name {}: {}", kBusName, e.getMessage());
    return nullptr;
  }
}

bool start_by_bus_name() {
  try {
    auto conn = sdbus::createSessionBusConnection();
    auto bus =
        sdbus::createProxy(*conn, sdbus::ServiceName{"org.freedesktop.DBus"},
                           sdbus::ObjectPath{"/org/freedesktop/DBus"});
    std::uint32_t result = 0;
    bus->callMethod("StartServiceByName")
        .onInterface("org.freedesktop.DBus")
        .withTimeout(std::chrono::seconds(5))
        .withArguments(std::string(kBusName), std::uint32_t{0})
        .storeResultsTo(result);
    // DBUS_START_REPLY_SUCCESS, or _ALREADY_RUNNING.
    return result == 1 || result == 2;
  } catch (const sdbus::Error&) {
    return false;
  }
}

#else

std::unique_ptr<BusName> BusName::take() {
  return nullptr;
}

bool start_by_bus_name() {
  return false;
}

#endif

}  // namespace acl::broker
