// SPDX-License-Identifier: Apache-2.0
// Provenance: specs/wm.md (pending), Android SDK Activity/ViewRoot docs, CTS
// ActivityLifecycleTests. No GPL-3.0 sources.
//
// Phase 0 placeholder for the wm subsystem (surfaces, activity lifecycle), and
// the display scale every presenter in the process draws at.
#include <atomic>

#include "wm/present.h"

namespace acl::wm {
const char* module_name() noexcept {
  return "wm";
}

namespace {
std::atomic<int> g_scale_120{120};
std::atomic<WindowLimitFn> g_window_limit{nullptr};
}  // namespace

void set_display_scale(int scale_120) noexcept {
  g_scale_120.store(scale_120 >= 60 && scale_120 <= 1200 ? scale_120 : 120);
}

int display_scale() noexcept {
  return g_scale_120.load();
}

void set_window_limit(WindowLimitFn fn) noexcept {
  g_window_limit.store(fn);
}

int window_limit(int pixels) noexcept {
  const WindowLimitFn fn = g_window_limit.load();
  return fn != nullptr ? fn(pixels) : 0;
}
}  // namespace acl::wm
