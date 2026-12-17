// SPDX-License-Identifier: Apache-2.0
// Provenance: linux/nl80211.h and linux/genetlink.h (kernel uapi), netlink(7),
// the kernel's Documentation/userspace-api/netlink. No GPL-3.0 sources.
#include "svc/net/wifi_bands.h"

#include "log/log.h"

#include <linux/genetlink.h>
#include <linux/netlink.h>
#include <linux/nl80211.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstring>
#include <optional>
#include <string_view>
#include <vector>

namespace acl::net {
namespace {

using Bytes = std::span<const std::byte>;
using Clock = std::chrono::steady_clock;
constexpr std::string_view kTag = "svc.net";
// The kernel answers in a millisecond or so. The caller may be an app's main
// thread.
constexpr std::chrono::seconds kAnswerWait{1};
// More than the kernel puts in one datagram of a dump (32 KiB).
constexpr std::size_t kReceive = 64 * 1024;

template <typename T>
std::optional<T> read(Bytes b) {
  if (b.size() < sizeof(T))
    return std::nullopt;
  T v;
  std::memcpy(&v, b.data(), sizeof v);
  return v;
}

// Calls f(type, value) for each attribute.
template <typename F>
void each_attribute(Bytes b, F&& f) {
  while (const auto a = read<nlattr>(b)) {
    if (a->nla_len < NLA_HDRLEN || a->nla_len > b.size())
      return;
    f(a->nla_type & NLA_TYPE_MASK,
      b.subspan(NLA_HDRLEN, a->nla_len - NLA_HDRLEN));
    const std::size_t next = NLA_ALIGN(a->nla_len);
    if (next >= b.size())
      return;
    b = b.subspan(next);
  }
}

class Socket {
 public:
  Socket()
      : fd_(::socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_GENERIC)) {}
  ~Socket() {
    if (fd_ >= 0)
      ::close(fd_);
  }
  Socket(const Socket&) = delete;
  Socket& operator=(const Socket&) = delete;

  // Sends one request with one attribute and calls answer(type, payload) for
  // each message of the reply, the payload starting at the attributes. False
  // when the kernel refuses it or does not finish in time.
  template <typename F>
  bool ask(std::uint16_t family,
           std::uint16_t flags,
           std::uint8_t command,
           std::uint16_t attribute,
           Bytes value,
           Clock::time_point deadline,
           F&& answer) {
    if (fd_ < 0)
      return false;
    const std::size_t head = NLMSG_HDRLEN + GENL_HDRLEN;
    const std::size_t len = head + NLA_HDRLEN + value.size();
    std::vector<std::byte> out(NLMSG_ALIGN(len));
    nlmsghdr h{};
    h.nlmsg_len = static_cast<std::uint32_t>(out.size());
    h.nlmsg_type = family;
    h.nlmsg_flags = static_cast<std::uint16_t>(NLM_F_REQUEST | flags);
    h.nlmsg_seq = ++seq_;
    std::memcpy(out.data(), &h, sizeof h);
    genlmsghdr g{};
    g.cmd = command;
    g.version = 1;
    std::memcpy(out.data() + NLMSG_HDRLEN, &g, sizeof g);
    nlattr a{};
    a.nla_len = static_cast<std::uint16_t>(NLA_HDRLEN + value.size());
    a.nla_type = attribute;
    std::memcpy(out.data() + head, &a, sizeof a);
    if (!value.empty())
      std::memcpy(out.data() + head + NLA_HDRLEN, value.data(), value.size());
    sockaddr_nl kernel{};
    kernel.nl_family = AF_NETLINK;
    if (::sendto(fd_, out.data(), out.size(), 0,
                 reinterpret_cast<const sockaddr*>(&kernel), sizeof kernel) < 0)
      return false;
    return receive(family, (flags & NLM_F_DUMP) != 0, deadline, answer);
  }

 private:
  template <typename F>
  bool receive(std::uint16_t family,
               bool dump,
               Clock::time_point deadline,
               F&& answer) {
    std::vector<std::byte> in(kReceive);
    for (;;) {
      const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
          deadline - Clock::now());
      if (left.count() <= 0)
        return false;
      pollfd p{fd_, POLLIN, 0};
      const int ready = ::poll(&p, 1, static_cast<int>(left.count()));
      if (ready < 0 && errno == EINTR)
        continue;
      if (ready <= 0)
        return false;
      sockaddr_nl from{};
      socklen_t from_len = sizeof from;
      const ssize_t n =
          ::recvfrom(fd_, in.data(), in.size(), MSG_DONTWAIT | MSG_TRUNC,
                     reinterpret_cast<sockaddr*>(&from), &from_len);
      if (n < 0 && (errno == EINTR || errno == EAGAIN))
        continue;
      if (n <= 0 || static_cast<std::size_t>(n) > in.size())
        return false;
      if (from.nl_pid != 0)
        continue;  // another process, not the kernel
      Bytes b(in.data(), static_cast<std::size_t>(n));
      while (const auto h = read<nlmsghdr>(b)) {
        if (h->nlmsg_len < NLMSG_HDRLEN || h->nlmsg_len > b.size())
          return false;
        if (h->nlmsg_seq == seq_) {
          if (h->nlmsg_type == NLMSG_DONE)
            return true;
          if (h->nlmsg_type == NLMSG_ERROR)
            return false;
          const std::size_t head = NLMSG_HDRLEN + GENL_HDRLEN;
          if (h->nlmsg_type == family && h->nlmsg_len >= head) {
            answer(b.subspan(head, h->nlmsg_len - head));
            if (!dump)
              return true;
          }
        }
        const std::size_t next = NLMSG_ALIGN(h->nlmsg_len);
        if (next >= b.size())
          break;
        b = b.subspan(next);
      }
    }
  }

  int fd_;
  std::uint32_t seq_ = 0;
};

}  // namespace

void add_wiphy_bands(Bytes attributes, WifiBands& bands) {
  const auto channel = [&](int, Bytes c) {
    std::uint32_t mhz = 0;
    bool disabled = false;
    each_attribute(c, [&](int type, Bytes v) {
      if (type == NL80211_FREQUENCY_ATTR_FREQ)
        mhz = read<std::uint32_t>(v).value_or(0);
      else if (type == NL80211_FREQUENCY_ATTR_DISABLED)
        disabled = true;
    });
    if (disabled)
      return;
    // The kernel's own ranges for the two bands. 6 GHz begins at 5925.
    if (mhz >= 4900 && mhz < 5925)
      bands.ghz5 = true;
    else if (mhz >= 5925 && mhz <= 7125)
      bands.ghz6 = true;
  };
  each_attribute(attributes, [&](int type, Bytes list) {
    if (type != NL80211_ATTR_WIPHY_BANDS)
      return;
    each_attribute(list, [&](int, Bytes band) {
      each_attribute(band, [&](int band_type, Bytes channels) {
        if (band_type == NL80211_BAND_ATTR_FREQS)
          each_attribute(channels, channel);
      });
    });
  });
}

WifiBands wifi_bands() {
  const Clock::time_point deadline = Clock::now() + kAnswerWait;
  Socket kernel;
  std::uint16_t family = 0;
  const std::string_view name{NL80211_GENL_NAME,
                              sizeof NL80211_GENL_NAME};  // with its NUL
  if (!kernel.ask(GENL_ID_CTRL, 0, CTRL_CMD_GETFAMILY, CTRL_ATTR_FAMILY_NAME,
                  std::as_bytes(std::span(name)), deadline,
                  [&](Bytes b) {
                    each_attribute(b, [&](int type, Bytes v) {
                      if (type == CTRL_ATTR_FAMILY_ID)
                        family = read<std::uint16_t>(v).value_or(0);
                    });
                  }) ||
      family == 0)
    return {};  // a kernel without Wi-Fi

  // Split: without it an old kernel leaves out what does not fit in 4 KiB.
  WifiBands bands;
  if (!kernel.ask(family, NLM_F_DUMP, NL80211_CMD_GET_WIPHY,
                  NL80211_ATTR_SPLIT_WIPHY_DUMP, {}, deadline,
                  [&](Bytes b) { add_wiphy_bands(b, bands); }))
    acl::log::w(kTag, "the kernel did not finish its list of Wi-Fi bands");
  return bands;
}

}  // namespace acl::net
