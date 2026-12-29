// SPDX-License-Identifier: Apache-2.0
// Provenance: original; Android SDK docs (android.text.InputType). No GPL-3.0
// sources.
#include <catch2/catch_test_macros.hpp>

#include "wm/ime_content.h"

using acl::wm::ime_content;

TEST_CASE("The keyboard is told what a field takes", "[ime]") {
  // InputType: class | variation | flags, as apps set them.
  CHECK(ime_content(0x00000001).purpose == 0);  // text
  CHECK(ime_content(0x0002c001).purpose ==
        0);  // a message: flags change nothing
  CHECK(ime_content(0x00000003).purpose == 4);   // phone
  CHECK(ime_content(0x00000002).purpose == 2);   // number: digits
  CHECK(ime_content(0x00002002).purpose == 3);   // decimal number
  CHECK(ime_content(0x00001002).purpose == 3);   // signed number
  CHECK(ime_content(0x00000011).purpose == 5);   // URL
  CHECK(ime_content(0x00000021).purpose == 6);   // e-mail
  CHECK(ime_content(0x000000d1).purpose == 6);   // e-mail in a web form
  CHECK(ime_content(0x00000061).purpose == 7);   // a person's name
  CHECK(ime_content(0x00000014).purpose == 10);  // date
  CHECK(ime_content(0x00000024).purpose == 11);  // time
  CHECK(ime_content(0x00000004).purpose == 12);  // date and time
  CHECK(ime_content(0).purpose == 0);            // TYPE_NULL
  CHECK(ime_content(0xffffffff).purpose == 0);   // no such class
}

TEST_CASE("A password is hidden and sensitive, and not completed", "[ime]") {
  for (const std::uint32_t type : {0x81u, 0x91u, 0xe1u}) {
    CHECK(ime_content(type).purpose == 8);
    CHECK(ime_content(type).hint == 0xc0);
  }
  CHECK(ime_content(0x12).purpose == 9);  // a number password is a PIN
  CHECK(ime_content(0x12).hint == 0xc0);
  CHECK(ime_content(0x01).hint == 0x1);
}
