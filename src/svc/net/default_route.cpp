// SPDX-License-Identifier: Apache-2.0
// Provenance: proc(5) and proc_net_route (/proc/net/route), the kernel's
// Documentation for /proc/net/ipv6_route, netdevice(7), rtnetlink(7). No
// GPL-3.0 sources.
#include "svc/net/default_route.h"

#include "log/log.h"

#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <net/if.h>
#include <net/route.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <optional>
#include <utility>
#include <vector>

namespace acl::net {
namespace {

using Transport = AndroidNetState::Transport;
constexpr std::string_view kTag = "svc.net";
// How long the links and routes must stay as they are before a change is told:
// an interface coming up is a dozen notices.
constexpr int kSettleMs = 200;
// The most that wait can add up to while notices keep coming.
constexpr int kSettleRounds = 10;

std::vector<std::string_view> fields(std::string_view line) {
  std::vector<std::string_view> out;
  constexpr std::string_view kBlank = " \t\r";
  for (std::size_t at = line.find_first_not_of(kBlank);
       at != std::string_view::npos;) {
    const std::size_t end = line.find_first_of(kBlank, at);
    out.push_back(line.substr(at, end - at));
    at = line.find_first_not_of(kBlank, end);
  }
  return out;
}

std::optional<std::uint32_t> number(std::string_view text, int base) {
  std::uint32_t v = 0;
  const auto [end, ec] =
      std::from_chars(text.data(), text.data() + text.size(), v, base);
  if (ec != std::errc{} || end != text.data() + text.size())
    return std::nullopt;
  return v;
}

bool all_zero(std::string_view hex) {
  return !hex.empty() && hex.find_first_not_of('0') == std::string_view::npos;
}

// One default route's interface, flags and metric.
struct Route {
  std::string_view interface;
  std::uint32_t flags = 0;
  std::uint32_t metric = 0;
};

// Iface Destination Gateway Flags RefCnt Use Metric Mask MTU Window IRTT; the
// heading fails as a number.
std::optional<Route> ipv4_default(const std::vector<std::string_view>& f) {
  if (f.size() < 8 || !all_zero(f[1]) || !all_zero(f[7]))
    return std::nullopt;
  const auto flags = number(f[3], 16);
  const auto metric = number(f[6], 10);
  if (!flags || !metric)
    return std::nullopt;
  return Route{f[0], *flags, *metric};
}

// Destination, its prefix length, source, its prefix length, next hop, metric,
// reference count, use, flags, interface; the numbers in hexadecimal.
std::optional<Route> ipv6_default(const std::vector<std::string_view>& f) {
  if (f.size() < 10 || !all_zero(f[0]) || !all_zero(f[1]))
    return std::nullopt;
  const auto metric = number(f[5], 16);
  const auto flags = number(f[8], 16);
  if (!flags || !metric)
    return std::nullopt;
  return Route{f[9], *flags, *metric};
}

template <typename Parse>
std::string best_default(
    std::string_view table,
    Parse parse,
    const std::function<bool(const std::string&)>& running) {
  std::string best;
  std::uint32_t best_metric = 0;
  while (!table.empty()) {
    const std::size_t end = table.find('\n');
    const std::optional<Route> r = parse(fields(table.substr(0, end)));
    table.remove_prefix(end == std::string_view::npos ? table.size() : end + 1);
    // The kernel keeps a rejecting IPv6 default on lo.
    if (!r || (r->flags & RTF_UP) == 0 || (r->flags & RTF_REJECT) != 0 ||
        r->interface == "lo")
      continue;
    if (!best.empty() && r->metric >= best_metric)
      continue;
    std::string name{r->interface};
    if (!running(name))
      continue;
    best = std::move(name);
    best_metric = r->metric;
  }
  return best;
}

std::string read_file(const char* path) {
  std::ifstream in(path);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

bool exists(const std::string& path) {
  return ::access(path.c_str(), F_OK) == 0;
}

}  // namespace

std::string default_route_interface(
    std::string_view route,
    std::string_view ipv6_route,
    const std::function<bool(const std::string&)>& running) {
  std::string name = best_default(route, ipv4_default, running);
  return name.empty() ? best_default(ipv6_route, ipv6_default, running) : name;
}

Transport interface_transport(const std::string& name,
                              const std::string& sys_class_net) {
  const std::string dir = sys_class_net + "/" + name;
  if (exists(dir + "/phy80211") || exists(dir + "/wireless") ||
      name.starts_with("wl"))
    return Transport::kWifi;
  if (name.starts_with("ww"))
    return Transport::kCellular;
  return Transport::kEthernet;
}

AndroidNetState kernel_net_state() {
  // The flags are asked of the kernel, not read from /sys, which may be
  // another network namespace's.
  const int s = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
  const std::string name = default_route_interface(
      read_file("/proc/net/route"), read_file("/proc/net/ipv6_route"),
      [s](const std::string& ifname) {
        ifreq req{};
        if (ifname.size() >= sizeof(req.ifr_name))
          return false;
        std::memcpy(req.ifr_name, ifname.data(), ifname.size());
        if (s < 0 || ::ioctl(s, SIOCGIFFLAGS, &req) != 0)
          return false;
        return (req.ifr_flags & IFF_UP) != 0 &&
               (req.ifr_flags & IFF_RUNNING) != 0;
      });
  if (s >= 0)
    ::close(s);
  AndroidNetState state;
  if (name.empty())
    return state;
  state.connected = true;
  state.validated = true;
  state.transport = interface_transport(name);
  state.metered = state.transport == Transport::kCellular;
  return state;
}

RouteWatch::RouteWatch(std::function<void()> changed)
    : changed_(std::move(changed)) {
  netlink_ = ::socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC | SOCK_NONBLOCK,
                      NETLINK_ROUTE);
  stop_ = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
  sockaddr_nl addr{};
  addr.nl_family = AF_NETLINK;
  addr.nl_groups = RTMGRP_LINK | RTMGRP_IPV4_ROUTE | RTMGRP_IPV6_ROUTE;
  if (netlink_ < 0 || stop_ < 0 ||
      ::bind(netlink_, reinterpret_cast<const sockaddr*>(&addr),
             sizeof(addr)) != 0) {
    acl::log::w(kTag, "no notice of route changes: {}", std::strerror(errno));
    return;
  }
  thread_ = std::thread([this] { run(); });
}

RouteWatch::~RouteWatch() {
  if (thread_.joinable()) {
    const std::uint64_t one = 1;
    (void)!::write(stop_, &one, sizeof(one));
    thread_.join();
  }
  if (netlink_ >= 0)
    ::close(netlink_);
  if (stop_ >= 0)
    ::close(stop_);
}

void RouteWatch::run() {
  std::array<pollfd, 2> fds{{{netlink_, POLLIN, 0}, {stop_, POLLIN, 0}}};
  // What a notice says is not read: it only means that the tables are to be
  // read again. A full queue (ENOBUFS) means the same.
  const auto drain = [this] {
    std::array<char, 8192> buf;
    while (::recv(netlink_, buf.data(), buf.size(), 0) >= 0 ||
           errno == ENOBUFS || errno == EINTR) {
    }
  };
  for (;;) {
    int n = ::poll(fds.data(), fds.size(), -1);
    if (n < 0 && errno == EINTR)
      continue;
    if (n < 0 || fds[1].revents != 0)
      return;
    for (int i = 0; n > 0 && i < kSettleRounds; ++i) {
      drain();
      n = ::poll(fds.data(), fds.size(), kSettleMs);
      if (fds[1].revents != 0)
        return;
    }
    changed_();
  }
}

}  // namespace acl::net
