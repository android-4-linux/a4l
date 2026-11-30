// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code; the X11 keysym ranges (keysymdef.h's published
// layout: Latin-1 and Unicode keysyms, 0xff00 function and keypad keys, 0xfe00
// ISO keys, 0x1008ff00 XF86 keys). No GPL-3.0 sources.
#ifndef ACL_INPUT_KEYSYM_TEXT_H_
#define ACL_INPUT_KEYSYM_TEXT_H_

#include <cstdint>

namespace acl::input {

// Whether a key types something (a letter, digit, symbol, a keypad digit), from
// its keysym. a4l logs such a key without its codes: they say what was typed,
// and the first keys an app gets are often a sign-in's. Function, cursor,
// modifier and media keys type nothing.
inline bool keysym_types_text(std::uint32_t keysym) {
  if ((keysym & 0xffff0000u) == 0x10080000u)  // XF86 media and launch keys
    return false;
  if (keysym >= 0xfe00 && keysym <= 0xffff)  // ISO, function, keypad, modifiers
    return keysym == 0xff80 /* KP_Space */ ||
           (keysym >= 0xffaa && keysym <= 0xffb9) /* KP operators, digits */ ||
           keysym == 0xffbd /* KP_Equal */;
  return keysym != 0;
}

}  // namespace acl::input

#endif  // ACL_INPUT_KEYSYM_TEXT_H_
