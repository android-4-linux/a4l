// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code. No GPL-3.0 sources.
//
// What of the window's input reaches the app while the user is asked about it.
// The dialog is the desktop's and modal for the app, which the compositor does
// not enforce. What began before the question ends as it would have; what
// begins during it is dropped whole, its end too when that comes after the
// answer.
#pragma once

#include <cstdint>
#include <set>
#include <variant>

#include "wm/present.h"

namespace acl::wm {

class InputGate {
 public:
  // Whether the app gets `ev`. On the present thread.
  bool pass(const InputEvent& ev, bool asking) {
    if (const auto* p = std::get_if<PointerInput>(&ev)) {
      if (p->action == PointerInput::Action::Down)
        dropping_ = asking;
      return !dropping_;
    }
    if (const auto* k = std::get_if<KeyInput>(&ev)) {
      if (k->action == KeyInput::Action::Up)
        return dropped_keys_.erase(k->keycode) == 0;
      if (asking)
        dropped_keys_.insert(k->keycode);
      return !asking;
    }
    return !asking;
  }

 private:
  bool dropping_ = false;  // the touch in progress began during a question
  std::set<std::uint32_t> dropped_keys_;
};

}  // namespace acl::wm
