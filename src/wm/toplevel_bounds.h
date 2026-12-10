// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design (xdg-shell protocol documentation for
// xdg_toplevel.configure and configure_bounds). No GPL-3.0 sources.
//
// The size a4l opens its window at. A compositor's configure of 0x0 leaves
// the size to the client, and the configure_bounds sent with it say how much
// room there is: on a desktop, the work area, the screen less its panels.
// a4l opens at the display's size, which on such a desktop is larger than the
// bounds. Opened at that size, the app is laid out at it and draws a frame,
// and the compositor then clamps the window to the work area: a resize that
// some apps never follow (Qt keeps the size it first set its window to, and
// draws its bottom rows off the window).
#ifndef ACL_WM_TOPLEVEL_BOUNDS_H
#define ACL_WM_TOPLEVEL_BOUNDS_H

#include <algorithm>

namespace acl::wm {

// Until a configure names a size (asked_w, asked_h > 0), a window of
// open_w x open_h is held to bounds_w x bounds_h, both in the compositor's
// units. Returns true and the size to take when the window is larger than
// the bounds in either direction; false when there is nothing to change: a
// size was asked for, no bounds were sent, or the window fits.
constexpr bool size_within_bounds(int asked_w,
                                  int asked_h,
                                  int open_w,
                                  int open_h,
                                  int bounds_w,
                                  int bounds_h,
                                  int* out_w,
                                  int* out_h) {
  if (asked_w > 0 && asked_h > 0)
    return false;
  if (bounds_w <= 0 || bounds_h <= 0 || open_w <= 0 || open_h <= 0)
    return false;
  if (open_w <= bounds_w && open_h <= bounds_h)
    return false;
  *out_w = std::min(open_w, bounds_w);
  *out_h = std::min(open_h, bounds_h);
  return true;
}

}  // namespace acl::wm

#endif  // ACL_WM_TOPLEVEL_BOUNDS_H
