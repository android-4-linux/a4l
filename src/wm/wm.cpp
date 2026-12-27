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
std::atomic<int> g_rotation_wanted{0};
std::atomic<bool> g_fullscreen_wanted{false};
std::atomic<bool> g_keep_screen_on{false};
}  // namespace

void set_display_scale(int scale_120) noexcept {
  g_scale_120.store(scale_120 >= 60 && scale_120 <= 1200 ? scale_120 : 120);
}

int display_scale() noexcept {
  return g_scale_120.load();
}

void set_rotation_wanted(int transform) noexcept {
  g_rotation_wanted.store(transform == 1 || transform == 3 ? transform : 0);
}

int rotation_wanted() noexcept {
  return g_rotation_wanted.load();
}

void set_fullscreen_wanted(bool wanted) noexcept {
  g_fullscreen_wanted.store(wanted);
}

bool fullscreen_wanted() noexcept {
  return g_fullscreen_wanted.load();
}

void set_keep_screen_on(bool wanted) noexcept {
  g_keep_screen_on.store(wanted);
}

bool keep_screen_on() noexcept {
  return g_keep_screen_on.load();
}

void set_window_limit(WindowLimitFn fn) noexcept {
  g_window_limit.store(fn);
}

int window_limit(int pixels) noexcept {
  const WindowLimitFn fn = g_window_limit.load();
  return fn != nullptr ? fn(pixels) : 0;
}
}  // namespace acl::wm
