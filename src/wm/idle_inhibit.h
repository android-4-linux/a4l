// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code, from the idle-inhibit-unstable-v1 protocol
// (MIT). No GPL-3.0 sources.
//
// Asks the compositor not to blank, dim or lock the screen for want of input
// (zwp_idle_inhibit_manager_v1). It holds while the surface is on the screen:
// for a window that is covered, minimized or gone the compositor lets the
// screen time out as usual.
#pragma once

#include <algorithm>
#include <cstdint>
#include <string_view>

#include <wl/client_helpers.hpp>
#include <wl/proxy_impl.hpp>
#include <wl/wl_ptr.hpp>

#include "idle_inhibit_v1_client.hpp"

namespace acl::wm {

namespace ii = idle_inhibit_unstable_v1::client;

class IdleInhibitManagerH
    : public ii::CZwpIdleInhibitManagerV1<IdleInhibitManagerH> {};
class IdleInhibitorH : public ii::CZwpIdleInhibitorV1<IdleInhibitorH> {};

class IdleInhibit {
 public:
  IdleInhibit() = default;
  IdleInhibit(const IdleInhibit&) = delete;
  IdleInhibit& operator=(const IdleInhibit&) = delete;

  // One of the registry's globals. True when it is the manager.
  bool see(std::string_view iface, std::uint32_t name, std::uint32_t ver) {
    if (iface != ii::zwp_idle_inhibit_manager_v1_traits::interface_name)
      return false;
    name_ = name;
    ver_ = ver;
    return true;
  }

  // Holds the screen on for `surface`, or lets it go. True when that changed.
  // Without a manager nothing is done.
  template <typename Registry>
  bool hold(Registry& registry, wl_proxy* surface, bool on) {
    if (on != inhibitor_.IsNull())
      return false;
    if (!on) {
      inhibitor_.Reset();
      return true;
    }
    if (name_ == 0 || surface == nullptr)
      return false;
    if (manager_.IsNull()) {
      if (wl_proxy* raw =
              registry.template Bind<ii::zwp_idle_inhibit_manager_v1_traits>(
                  name_,
                  std::min(ver_,
                           ii::zwp_idle_inhibit_manager_v1_traits::version)))
        manager_.Attach(raw);
    }
    if (manager_.IsNull())
      return false;
    if (wl_proxy* raw = wl::construct<
            ii::zwp_idle_inhibitor_v1_traits,
            ii::zwp_idle_inhibit_manager_v1_traits::Op::CreateInhibitor>(
            *manager_.Get(), surface))
      inhibitor_.Attach(raw);
    return !inhibitor_.IsNull();
  }

 private:
  std::uint32_t name_ = 0, ver_ = 0;
  wl::WlPtr<IdleInhibitManagerH> manager_;
  wl::WlPtr<IdleInhibitorH> inhibitor_;
};

}  // namespace acl::wm
