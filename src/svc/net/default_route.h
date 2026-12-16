// SPDX-License-Identifier: Apache-2.0
// Provenance: proc(5) and proc_net_route (/proc/net/route), the kernel's
// Documentation for /proc/net/ipv6_route, netdevice(7), rtnetlink(7). No
// GPL-3.0 sources.
//
// What the kernel says of the host's network, for a daemon that does not. A
// systemd-networkd may own its bus name and answer nothing (the SA8155P's
// does), while the host is online. The routing table then tells what
// ConnectivityManager needs: whether there is a way out, and through which
// interface.
#ifndef ACL_SVC_NET_DEFAULT_ROUTE_H
#define ACL_SVC_NET_DEFAULT_ROUTE_H

#include <functional>
#include <string>
#include <string_view>
#include <thread>

#include "svc/net/net_backend.h"

namespace acl::net {

// The interface of the default route with the lowest metric among those
// `running` accepts, from the text of /proc/net/route and
// /proc/net/ipv6_route; IPv4's where both have one. Empty when there is none.
// A line that does not parse is passed over.
std::string default_route_interface(
    std::string_view route,
    std::string_view ipv6_route,
    const std::function<bool(const std::string&)>& running);

// The kind of network interface `name` is. `sys_class_net` is /sys/class/net;
// where it does not show the interface, its name decides.
AndroidNetState::Transport interface_transport(
    const std::string& name,
    const std::string& sys_class_net = "/sys/class/net");

// The host's state by its routing table: connected when a default route leaves
// through an interface that is up and has a carrier. Nothing is sent, so a
// network that leads nowhere still reads as validated, as networkd's does.
AndroidNetState kernel_net_state();

// Calls `changed` on a thread of its own some time after the kernel's links or
// routes change, once for changes that come together. Where the kernel's
// notices cannot be had it calls nothing.
class RouteWatch {
 public:
  explicit RouteWatch(std::function<void()> changed);
  ~RouteWatch();
  RouteWatch(const RouteWatch&) = delete;
  RouteWatch& operator=(const RouteWatch&) = delete;

 private:
  void run();

  std::function<void()> changed_;
  int netlink_ = -1;
  int stop_ = -1;
  std::thread thread_;
};

}  // namespace acl::net

#endif  // ACL_SVC_NET_DEFAULT_ROUTE_H
