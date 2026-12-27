// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l tests. No GPL-3.0 sources.
#pragma once

#include <sys/stat.h>

#include <catch2/catch_test_macros.hpp>

namespace acl::test {

// How many descriptors of the process are of the file `fd` is of. Not how
// many are open: a thread another case left behind can close its own meanwhile.
inline int descriptors_of(int fd) {
  struct stat want{}, st{};
  REQUIRE(::fstat(fd, &want) == 0);
  int n = 0;
  for (int i = 0; i < 1024; ++i)
    if (::fstat(i, &st) == 0 && st.st_dev == want.st_dev &&
        st.st_ino == want.st_ino)
      ++n;
  return n;
}

}  // namespace acl::test
