// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code, from the xdg-foreign-unstable-v2 protocol
// (MIT). No GPL-3.0 sources.
//
// Gives the window a handle other programs can name it by (zxdg_exporter_v2).
// The desktop's dialogs take it as their parent, and then stay over the window.
#pragma once

#include <algorithm>
#include <cstdint>
#include <string_view>

#include <wl/client_helpers.hpp>
#include <wl/proxy_impl.hpp>
#include <wl/wl_ptr.hpp>

#include "wm/shown_window.h"
#include "xdg_foreign_v2_client.hpp"

namespace acl::wm {

namespace xf = xdg_foreign_unstable_v2::client;

class ToplevelExporterH : public xf::CZxdgExporterV2<ToplevelExporterH> {};
class ToplevelExportedH : public xf::CZxdgExportedV2<ToplevelExportedH> {
 public:
  void OnHandle(const char* handle) override {
    shown_window().set_handle(handle != nullptr ? handle : "");
  }
};

class ToplevelExport {
 public:
  ToplevelExport() = default;
  ToplevelExport(const ToplevelExport&) = delete;
  ToplevelExport& operator=(const ToplevelExport&) = delete;
  ~ToplevelExport() {
    if (!exported_.IsNull())
      shown_window().set_handle({});
  }

  // One of the registry's globals. True when it is the exporter.
  bool see(std::string_view iface, std::uint32_t name, std::uint32_t ver) {
    if (iface != xf::zxdg_exporter_v2_traits::interface_name)
      return false;
    name_ = name;
    ver_ = ver;
    return true;
  }

  // `surface` has to be an xdg_toplevel already. Without an exporter (Weston,
  // cage) nothing is done.
  template <typename Registry>
  void run(Registry& registry, wl_proxy* surface) {
    if (name_ == 0)
      return;
    if (exporter_.IsNull()) {  // not on a second run, for a window shown again
      if (wl_proxy* raw = registry.template Bind<xf::zxdg_exporter_v2_traits>(
              name_, std::min(ver_, xf::zxdg_exporter_v2_traits::version)))
        exporter_.Attach(raw);
    }
    if (exporter_.IsNull())
      return;
    drop();
    (void)wl::SetupHandler(
        exported_,
        wl::construct<xf::zxdg_exported_v2_traits,
                      xf::zxdg_exporter_v2_traits::Op::ExportToplevel>(
            *exporter_.Get(), surface));
  }

  // The toplevel is going: its handle with it. run() exports the next one.
  void drop() {
    if (exported_.IsNull())
      return;
    exported_.Reset();
    shown_window().set_handle({});
  }

 private:
  std::uint32_t name_ = 0, ver_ = 0;
  wl::WlPtr<ToplevelExporterH> exporter_;
  wl::WlPtr<ToplevelExportedH> exported_;
};

}  // namespace acl::wm
