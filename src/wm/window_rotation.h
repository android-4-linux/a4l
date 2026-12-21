// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design (Wayland protocol documentation for
// wl_surface.set_buffer_transform and wl_output.transform; xdg-shell for the
// maximized and fullscreen states). No GPL-3.0 sources.
//
// An app that asks for landscape on a screen held upright. Android turns the
// display for it. A Wayland client cannot turn an output, and does not need
// to: it hands the compositor a landscape buffer and says the buffer is
// turned (wl_surface.set_buffer_transform). The window keeps the portrait
// size the compositor gave it, the app is told the swapped size and lays out
// in landscape, and the user turns the phone. Points the compositor reports
// (a finger, the pointer) stay in the window's upright units and are turned
// here to the app's.
#ifndef ACL_WM_WINDOW_ROTATION_H
#define ACL_WM_WINDOW_ROTATION_H

namespace acl::wm {

// The wl_output.transform values a4l presents at.
inline constexpr int kRotateNone = 0;
inline constexpr int kRotate90 = 1;   // landscape: the phone turned left
inline constexpr int kRotate270 = 3;  // reverse landscape: turned right

// The transform to present at. `wanted` is what the app asked for (one of
// the values above). It is followed only where the compositor has given the
// window a size taller than wide and the window fills what it was given
// (`fills`: maximized or fullscreen, a phone's shell). A floating window on a
// desktop is left as it is: its shape is the user's.
constexpr int rotation_for(int wanted, int asked_w, int asked_h, bool fills) {
  if ((wanted != kRotate90 && wanted != kRotate270) || !fills)
    return kRotateNone;
  return asked_w > 0 && asked_h > asked_w ? wanted : kRotateNone;
}

// When an app that hides its system bars gets a fullscreen window.
enum class FullscreenMode {
  kFilling,  // where the window already fills its screen (the default)
  kAlways,   // wherever the app asks (ACL_FULLSCREEN=app)
  kNever,    // ACL_FULLSCREEN=off
};

// Whether to ask the compositor for a fullscreen window. `wanted`: the app
// hides its system bars. `fills`: the window is maximized or fullscreen now.
// On a phone's shell every window fills the screen and the bars the app
// hides are the shell's, so the window is made fullscreen. A floating
// window on a desktop is left as it is unless the user asks otherwise: an
// app that hides its status bar for a splash screen would take the whole
// monitor for a second.
constexpr bool fullscreen_for(FullscreenMode mode, bool wanted, bool fills) {
  if (!wanted || mode == FullscreenMode::kNever)
    return false;
  return fills || mode == FullscreenMode::kAlways;
}

// A point in a window of sw x sh units, as the point of the turned picture
// it lies on (a picture of sh x sw for the two turns).
constexpr void rotate_point(int rot,
                            double sw,
                            double sh,
                            double x,
                            double y,
                            double* rx,
                            double* ry) {
  if (rot == kRotate90) {
    *rx = y;
    *ry = sw - x;
  } else if (rot == kRotate270) {
    *rx = sh - y;
    *ry = x;
  } else {
    *rx = x;
    *ry = y;
  }
}

}  // namespace acl::wm

#endif  // ACL_WM_WINDOW_ROTATION_H
