// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test. No GPL-3.0 sources.
#include "runtime/system_root.h"

#include <catch2/catch_test_macros.hpp>

#include <sys/wait.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;
using acl::runtime::bind_system_root;

namespace {

struct SystemTree {
  fs::path dir;
  SystemTree() {
    std::string tmpl = (fs::temp_directory_path() / "a4l-sys-XXXXXX").string();
    dir = ::mkdtemp(tmpl.data());
    fs::create_directories(dir / "system/etc");
    fs::create_directories(dir / "system/fonts");
    std::ofstream(dir / "system/etc/fonts.xml") << "<familyset/>\n";
    std::ofstream(dir / "system/fonts/Test.ttf") << "font";
  }
  ~SystemTree() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
};

// Runs `body` in a child (a user namespace wants a process of one thread,
// and the test's own process keeps its view of the machine). 0 is a pass,
// 77 that this machine allows no user namespace, anything else a failure.
template <typename F>
int in_child(F body) {
  const pid_t pid = ::fork();
  if (pid == 0)
    ::_exit(body());
  int status = 0;
  ::waitpid(pid, &status, 0);
  return WIFEXITED(status) ? WEXITSTATUS(status) : 99;
}

}  // namespace

TEST_CASE("a runtime's system/ is at /system and /fonts in a root of its own",
          "[system-root]") {
  const SystemTree t;
  const std::string sys = (t.dir / "system").string();
  const std::string here = fs::current_path().string();
  const int rc = in_child([&] {
    std::string why;
    if (!bind_system_root(sys, "", true, why))
      return why.find("unshare") != std::string::npos ? 77 : 1;
    // The runtime's files at the fixed paths, read-only.
    if (!fs::exists("/system/etc/fonts.xml") || !fs::exists("/fonts/Test.ttf"))
      return 2;
    if (std::ofstream("/system/etc/written").good())
      return 3;
    // The machine's other directories as they were, and where it was.
    if (!fs::exists("/usr") || !fs::exists("/proc/self") ||
        !fs::exists(t.dir / "system/fonts/Test.ttf"))
      return 4;
    if (fs::current_path().string() != here)
      return 5;
    return 0;
  });
  if (rc == 77) {
    SKIP("this machine gives an unprivileged process no user namespace");
  }
  CHECK(rc == 0);
  // And nothing of it outside: the machine's root is unchanged.
  std::error_code ec;
  CHECK_FALSE(fs::exists("/fonts/Test.ttf", ec));
}

TEST_CASE(
    "a directory that is not a system tree is refused, and nothing is "
    "changed",
    "[system-root]") {
  const SystemTree t;
  const int rc = in_child([&] {
    std::string why;
    if (bind_system_root((t.dir / "nowhere").string(), "", true, why))
      return 1;
    if (why.find("fonts.xml") == std::string::npos)
      return 2;
    return fs::exists("/system/etc/fonts.xml") ? 3 : 0;
  });
  CHECK(rc == 0);
}
