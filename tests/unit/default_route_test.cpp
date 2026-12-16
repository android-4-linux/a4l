// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test code. No GPL-3.0 sources.
//
// The host's state by the kernel's routing table, used when systemd-networkd
// does not answer: which interface the default route leaves through, and of
// what kind it is.
#include "acl_config.h"

#if ACL_HAVE_SDBUS  // svc/net is built with sdbus-c++ only

#include <catch2/catch_test_macros.hpp>

#include <stdlib.h>
#include <filesystem>
#include <string>

#include "svc/net/default_route.h"

using acl::net::default_route_interface;
using acl::net::interface_transport;
using Transport = acl::net::AndroidNetState::Transport;

namespace {

const std::string kHead =
    "Iface\tDestination\tGateway \tFlags\tRefCnt\tUse\tMetric\tMask\t\tMTU\t"
    "Window\tIRTT \n";
// An SA8155P's shape: a vehicle network and Wi-Fi, each with a default route.
const std::string kVlan =
    "vlan1\t00000000\t010200C0\t0003\t0\t0\t1025\t00000000\t0\t0\t0\n";
const std::string kWlan =
    "wlan0\t00000000\t016433C6\t0003\t0\t0\t500\t00000000\t0\t0\t0\n";
const std::string kSubnet =
    "eth0\t006433C6\t00000000\t0001\t0\t0\t0\t00FFFFFF\t0\t0\t0\n";
const std::string kZero(32, '0');

std::string v6(const std::string& dest,
               const std::string& len,
               const std::string& metric,
               const std::string& flags,
               const std::string& ifname) {
  return dest + " " + len + " " + kZero + " 00 " + kZero + " " + metric +
         " 00000001 00000000 " + flags + "   " + ifname + "\n";
}

bool all(const std::string&) {
  return true;
}

}  // namespace

TEST_CASE("the default route with the lowest metric is used", "[net]") {
  CHECK(default_route_interface(kHead + kVlan + kSubnet + kWlan, "", all) ==
        "wlan0");
  CHECK(default_route_interface(kHead + kWlan + kVlan, "", all) == "wlan0");
}

TEST_CASE("an interface that is not running is passed over", "[net]") {
  const auto not_wlan = [](const std::string& n) { return n != "wlan0"; };
  CHECK(default_route_interface(kHead + kVlan + kWlan, "", not_wlan) ==
        "vlan1");
  CHECK(default_route_interface(kHead + kWlan, "", not_wlan).empty());
}

TEST_CASE("a route to a subnet is not a way out", "[net]") {
  CHECK(default_route_interface(kHead + kSubnet, "", all).empty());
  CHECK(default_route_interface(
            "", v6("fe80" + std::string(28, '0'), "40", "100", "00000001", "e"),
            all)
            .empty());
  // 0.0.0.0/1, as a VPN may add beside the default.
  CHECK(default_route_interface(
            "tun0\t00000000\t00000000\t0001\t0\t0\t0\t00000080\t0\t0\t0\n", "",
            all)
            .empty());
}

TEST_CASE("IPv6's default is used where IPv4 has none", "[net]") {
  const std::string reject = v6(kZero, "00", "ffffffff", "00200200", "lo");
  CHECK(default_route_interface(kHead, reject, all).empty());
  const std::string v6_eth = v6(kZero, "00", "00000400", "00450003", "eth0");
  CHECK(default_route_interface(kHead, reject + v6_eth, all) == "eth0");
  CHECK(default_route_interface(kHead + kWlan, v6_eth, all) == "wlan0");
}

TEST_CASE("a route that is down or rejects is passed over", "[net]") {
  CHECK(default_route_interface(
            "eth0\t00000000\t00000000\t0002\t0\t0\t0\t00000000\t0\t0\t0\n", "",
            all)
            .empty());
  CHECK(default_route_interface(
            "eth0\t00000000\t00000000\t0201\t0\t0\t0\t00000000\t0\t0\t0\n", "",
            all)
            .empty());
}

TEST_CASE("text that is not a routing table gives no interface", "[net]") {
  for (const char* text :
       {"", "\n\n", "eth0", "eth0\t00000000\t0\tzz\t0\t0\t0\t00000000",
        "eth0\t00000000\t0\t0003\t0\t0\t99999999999\t00000000", "\t \t\r\n"}) {
    CHECK(default_route_interface(text, text, all).empty());
  }
  // A last line with no newline still counts.
  CHECK(default_route_interface(kWlan.substr(0, kWlan.size() - 1), "", all) ==
        "wlan0");
}

TEST_CASE("an interface's kind is the kernel's, then its name's", "[net]") {
  std::string dir = std::filesystem::temp_directory_path() / "a4l-net-XXXXXX";
  REQUIRE(::mkdtemp(dir.data()) != nullptr);
  std::filesystem::create_directories(dir + "/radio/phy80211");
  std::filesystem::create_directories(dir + "/eth0");
  CHECK(interface_transport("radio", dir) == Transport::kWifi);
  CHECK(interface_transport("eth0", dir) == Transport::kEthernet);
  CHECK(interface_transport("wlan0", dir) == Transport::kWifi);
  CHECK(interface_transport("wwan0", dir) == Transport::kCellular);
  std::filesystem::remove_all(dir);
}

#endif  // ACL_HAVE_SDBUS
