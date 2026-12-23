// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design (#669, broker and activation). D-Bus
// specification, "Message Bus Starting Services". No GPL-3.0 sources.
//
// The broker's name on the session bus. It is how the bus starts the broker
// (a service file names it), and how a session tells that one runs. It
// carries nothing: the broker's interface is its socket, and the name has no
// object and takes no call of a4l's, since any program on the bus can reach
// it.
#ifndef ACL_BROKER_BUS_NAME_H
#define ACL_BROKER_BUS_NAME_H

#include <poll.h>

#include <memory>
#include <string_view>
#include <vector>

namespace acl::broker {

inline constexpr std::string_view kBusName =
    "io.github.android_4_linux.a4l.Broker";

// The name, held for as long as this lives. The broker has one thread and
// its own poll loop, so the connection is served from that loop.
class BusName {
 public:
  // Null where a4l is built without sdbus-c++, there is no session bus, or
  // the name is another process's: the broker runs the same without it.
  static std::unique_ptr<BusName> take();
  virtual ~BusName() = default;
  // The descriptors to add to a poll, each time before it.
  virtual void add_poll(std::vector<pollfd>& fds) const = 0;
  // After the poll: what the bus sent is handled. False when the bus is gone.
  virtual bool process() = 0;
};

// Asks the session bus to start the broker by its name. True when the bus
// says it runs or was started; false with no bus, no service file for the
// name, or a service that did not start.
bool start_by_bus_name();

}  // namespace acl::broker

#endif  // ACL_BROKER_BUS_NAME_H
