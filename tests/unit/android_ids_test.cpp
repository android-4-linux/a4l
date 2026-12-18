// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test code. No GPL-3.0 sources.
//
// The numbers of Android's user and group names.
#include <catch2/catch_test_macros.hpp>

#include "runtime/android_ids.h"

using acl::runtime::android_id;

TEST_CASE("android ids: system names") {
  CHECK(android_id("root") == 0);
  CHECK(android_id("system") == 1000);
  CHECK(android_id("inet") == 3003);
  CHECK(android_id("nobody") == 9999);
}

TEST_CASE("android ids: an app and its cache group") {
  CHECK(android_id("u0_a0") == 10000);
  CHECK(android_id("u0_a123") == 10123);
  CHECK(android_id("u0_a123_cache") == 20123);
}

TEST_CASE("android ids: digits are the number") {
  CHECK(android_id("0") == 0);
  CHECK(android_id("10123") == 10123);
}

TEST_CASE("android ids: what Android does not have") {
  for (const char* name : {"", "wheel", "u0_a", "u0_a_cache", "u0_a12x", "-1",
                           "u0_a99999", "12x", "99999999999"})
    CHECK(android_id(name) == -1);
}
