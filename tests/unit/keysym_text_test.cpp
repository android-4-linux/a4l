// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test; X11 keysym values (keysymdef.h). No GPL-3.0
// sources.
#include "input/keysym_text.h"

#include <catch2/catch_test_macros.hpp>

using acl::input::keysym_types_text;

TEST_CASE("keysym types text: letters, digits, symbols, keypad digits",
          "[keysym]") {
  CHECK(keysym_types_text(0x61));       // a
  CHECK(keysym_types_text(0x41));       // A
  CHECK(keysym_types_text(0x31));       // 1
  CHECK(keysym_types_text(0x40));       // at
  CHECK(keysym_types_text(0x20));       // space
  CHECK(keysym_types_text(0xe9));       // eacute (Latin-1)
  CHECK(keysym_types_text(0x6c1));      // Cyrillic (legacy range)
  CHECK(keysym_types_text(0x10020ac));  // a Unicode keysym (euro sign)
  CHECK(keysym_types_text(0xffb5));     // KP_5
  CHECK(keysym_types_text(0xffab));     // KP_Add
  CHECK(keysym_types_text(0xff80));     // KP_Space
}

TEST_CASE("keysym types text: function, cursor, modifier, media keys",
          "[keysym]") {
  CHECK_FALSE(keysym_types_text(0xff09));      // Tab
  CHECK_FALSE(keysym_types_text(0xff0d));      // Return
  CHECK_FALSE(keysym_types_text(0xff08));      // BackSpace
  CHECK_FALSE(keysym_types_text(0xff1b));      // Escape
  CHECK_FALSE(keysym_types_text(0xff51));      // Left
  CHECK_FALSE(keysym_types_text(0xffe1));      // Shift_L
  CHECK_FALSE(keysym_types_text(0xffe9));      // Alt_L
  CHECK_FALSE(keysym_types_text(0xffbe));      // F1
  CHECK_FALSE(keysym_types_text(0xfe03));      // ISO_Level3_Shift
  CHECK_FALSE(keysym_types_text(0xff8d));      // KP_Enter
  CHECK_FALSE(keysym_types_text(0x1008ff13));  // XF86AudioRaiseVolume
  CHECK_FALSE(keysym_types_text(0));           // NoSymbol
}
