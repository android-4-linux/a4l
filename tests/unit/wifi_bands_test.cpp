// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test; linux/nl80211.h (kernel uapi). No GPL-3.0
// sources.
#include "acl_config.h"

#if ACL_HAVE_SDBUS  // svc/net is built with sdbus-c++ only

#include <catch2/catch_test_macros.hpp>

#include "svc/net/wifi_bands.h"

#include <linux/netlink.h>
#include <linux/nl80211.h>

#include <cstring>
#include <initializer_list>
#include <vector>

namespace {

using acl::net::add_wiphy_bands;
using acl::net::WifiBands;
using Buffer = std::vector<std::byte>;

Buffer attribute(int type, const Buffer& value) {
  nlattr a{};
  a.nla_len = static_cast<std::uint16_t>(NLA_HDRLEN + value.size());
  a.nla_type = static_cast<std::uint16_t>(type);
  Buffer out(NLA_ALIGN(a.nla_len));
  std::memcpy(out.data(), &a, sizeof a);
  if (!value.empty())
    std::memcpy(out.data() + NLA_HDRLEN, value.data(), value.size());
  return out;
}

Buffer join(std::initializer_list<Buffer> parts) {
  Buffer out;
  for (const Buffer& p : parts)
    out.insert(out.end(), p.begin(), p.end());
  return out;
}

Buffer channel(std::uint32_t mhz, int flag = 0) {
  Buffer freq(sizeof mhz);
  std::memcpy(freq.data(), &mhz, sizeof mhz);
  Buffer c = attribute(NL80211_FREQUENCY_ATTR_FREQ, freq);
  if (flag != 0)
    c = join({c, attribute(flag, {})});
  return attribute(NLA_F_NESTED, c);
}

Buffer wiphy(std::initializer_list<Buffer> channels) {
  return join({attribute(NL80211_ATTR_WIPHY, Buffer(4)),
               attribute(NL80211_ATTR_WIPHY_BANDS | NLA_F_NESTED,
                         attribute(0, attribute(NL80211_BAND_ATTR_FREQS,
                                                join(channels))))});
}

WifiBands bands(const Buffer& message) {
  WifiBands b;
  add_wiphy_bands(message, b);
  return b;
}

TEST_CASE("wifi bands: tells the bands apart", "[net]") {
  CHECK(bands(wiphy({channel(2412)})) == WifiBands{false, false});
  CHECK(bands(wiphy({channel(2412), channel(5180)})) == WifiBands{true, false});
  CHECK(bands(wiphy({channel(5905)})) == WifiBands{true, false});
  CHECK(bands(wiphy({channel(5935)})) == WifiBands{false, true});
  CHECK(bands(wiphy({channel(7115)})) == WifiBands{false, true});
  CHECK(bands(wiphy({channel(58320)})) == WifiBands{false, false});
}

TEST_CASE("wifi bands: leaves out disabled channels", "[net]") {
  const int off = NL80211_FREQUENCY_ATTR_DISABLED;
  CHECK(bands(wiphy({channel(5180, off), channel(5955, off)})) ==
        WifiBands{false, false});
  CHECK(bands(wiphy({channel(5955, off), channel(5975)})) ==
        WifiBands{false, true});
  // No IR: not for an access point, but a client may connect.
  CHECK(bands(wiphy({channel(5955, NL80211_FREQUENCY_ATTR_NO_IR)})) ==
        WifiBands{false, true});
}

TEST_CASE("wifi bands: adds up over messages", "[net]") {
  WifiBands b;
  add_wiphy_bands(wiphy({channel(5180)}), b);
  add_wiphy_bands(wiphy({channel(5955)}), b);
  add_wiphy_bands(wiphy({channel(2412)}), b);
  CHECK(b == WifiBands{true, true});
}

TEST_CASE("wifi bands: takes a message cut anywhere", "[net]") {
  const Buffer whole = wiphy({channel(5180), channel(5955)});
  for (std::size_t n = 0; n < whole.size(); ++n)
    (void)bands(Buffer(whole.begin(), whole.begin() + static_cast<long>(n)));
  // A length of zero must not loop.
  CHECK(bands(Buffer(64)) == WifiBands{false, false});
}

}  // namespace

#endif  // ACL_HAVE_SDBUS
