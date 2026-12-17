// SPDX-License-Identifier: Apache-2.0
// Provenance: linux/nl80211.h and linux/genetlink.h (kernel uapi), netlink(7),
// the kernel's Documentation/userspace-api/netlink. No GPL-3.0 sources.
//
// The bands the host's Wi-Fi hardware can use, from the kernel (nl80211), for
// WifiManager.is5GHzBandSupported and is6GHzBandSupported. The network daemons
// do not all say, and iw is not on every host.
#ifndef ACL_SVC_NET_WIFI_BANDS_H
#define ACL_SVC_NET_WIFI_BANDS_H

#include <cstddef>
#include <cstdint>
#include <span>

namespace acl::net {

struct WifiBands {
  bool ghz5 = false;
  bool ghz6 = false;

  bool operator==(const WifiBands&) const noexcept = default;
};

// Adds to `bands` what one NL80211_CMD_NEW_WIPHY message says, given its
// attributes (what follows the generic netlink header). A channel counts unless
// the driver or the regulatory rules have it disabled; one that only a client
// may use counts. An attribute that does not fit ends the list it is in.
void add_wiphy_bands(std::span<const std::byte> attributes, WifiBands& bands);

// Asks the kernel, each time: an adapter can be plugged in, and the rules
// change with the country. Needs no privilege. All false where there is no
// Wi-Fi hardware, none in this network namespace, or no answer within a second.
WifiBands wifi_bands();

}  // namespace acl::net

#endif  // ACL_SVC_NET_WIFI_BANDS_H
