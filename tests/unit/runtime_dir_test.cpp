// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test. No GPL-3.0 sources.
#include "runtime/runtime_dir.h"

#include <catch2/catch_test_macros.hpp>

#include <stdlib.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>

namespace fs = std::filesystem;
using acl::runtime::preload_with;
using acl::runtime::preload_without;
using acl::runtime::runtime_dir_apply;
using acl::runtime::runtime_dir_plan;
using acl::runtime::runtime_dir_zlib_preload;
using acl::runtime::RuntimeDirPlan;

namespace {

struct Staged {
  fs::path dir;
  explicit Staged(const std::string& manifest) {
    std::string tmpl = (fs::temp_directory_path() / "a4l-rt-XXXXXX").string();
    dir = ::mkdtemp(tmpl.data());
    for (const char* f :
         {"art/lib64/libart.so", "art/lib64/libacl_graphics_jni.so",
          "fw/bcp/framework-minus-apex.jar", "fw/bcp/ext.jar",
          "fw/aclshims.jar", "fw/hostboot.jar", "fw/framework-res.apk",
          "fw/x86_64/boot.art", "bionic/linker64", "system/etc/fonts.xml"})
      touch(f);
    std::ofstream(dir / "MANIFEST") << manifest;
  }
  void touch(const std::string& rel) const {
    fs::create_directories((dir / rel).parent_path());
    std::ofstream(dir / rel) << "x";
  }
  ~Staged() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
};

std::map<std::string, std::string> as_map(const RuntimeDirPlan& p) {
  return {p.env.begin(), p.env.end()};
}

// Restores a variable when the test is done with it.
struct EnvGuard {
  std::string name;
  bool had = false;
  std::string old;
  explicit EnvGuard(std::string n) : name(std::move(n)) {
    if (const char* v = std::getenv(name.c_str())) {
      had = true;
      old = v;
    }
  }
  ~EnvGuard() {
    if (had)
      ::setenv(name.c_str(), old.c_str(), 1);
    else
      ::unsetenv(name.c_str());
  }
};

}  // namespace

TEST_CASE("a staged runtime gives a4l's whole environment", "[runtime-dir]") {
  const Staged s("layout=3\narch=x86_64\na4l_rev=abc\n");
  RuntimeDirPlan plan;
  std::string error;
  REQUIRE(runtime_dir_plan(s.dir.string(), "x86_64", plan, error));
  const auto env = as_map(plan);
  const std::string d = s.dir.string();
  CHECK(env.at("ACL_ART_HOME") == d + "/art");
  // The framework jars that are there, in order, then a4l's shims.
  CHECK(env.at("ACL_ART_BOOTCLASSPATH") ==
        d + "/fw/bcp/framework-minus-apex.jar:" + d + "/fw/bcp/ext.jar:" + d +
            "/fw/aclshims.jar");
  CHECK(env.at("ACL_ART_HOST_BOOTSTRAP") == d + "/fw/hostboot.jar");
  CHECK(env.at("ACL_ART_FRAMEWORK_RES") == d + "/fw/framework-res.apk");
  CHECK(env.at("ACL_ART_BOOT_IMAGE") == d + "/fw/boot.art");
  CHECK(env.at("ACL_ART_GRAPHICS_LIB") ==
        d + "/art/lib64/libacl_graphics_jni.so");
  CHECK(env.at("ACL_BIONIC_LINKER") == d + "/bionic/linker64");
  CHECK(env.count("ACL_ART_GLES_LIB") == 0);  // not staged here
  CHECK(env.count("ACL_WEBVIEW_APK") == 0);
  CHECK(plan.lib_dir == d + "/art/lib64");
  CHECK(plan.has_system);
}

TEST_CASE("what is not a runtime for this a4l is refused", "[runtime-dir]") {
  RuntimeDirPlan plan;
  std::string error;
  SECTION("another layout") {
    const Staged s("layout=2\narch=x86_64\n");
    CHECK_FALSE(runtime_dir_plan(s.dir.string(), "x86_64", plan, error));
    CHECK(error.find("layout") != std::string::npos);
  }
  SECTION("another architecture") {
    const Staged s("layout=3\narch=aarch64\n");
    CHECK_FALSE(runtime_dir_plan(s.dir.string(), "x86_64", plan, error));
    CHECK(error.find("aarch64") != std::string::npos);
  }
  SECTION("a file of the layout missing") {
    const Staged s("layout=3\narch=x86_64\n");
    fs::remove(s.dir / "fw/hostboot.jar");
    CHECK_FALSE(runtime_dir_plan(s.dir.string(), "x86_64", plan, error));
    CHECK(error.find("hostboot.jar") != std::string::npos);
  }
  SECTION("no MANIFEST, and no directory") {
    const Staged s("");
    fs::remove(s.dir / "MANIFEST");
    CHECK_FALSE(runtime_dir_plan(s.dir.string(), "x86_64", plan, error));
    CHECK(error.find("MANIFEST") != std::string::npos);
    CHECK_FALSE(runtime_dir_plan("/nonexistent/a4l-rt", "x86_64", plan, error));
  }
}

TEST_CASE("what is set already wins over the runtime", "[runtime-dir]") {
  const EnvGuard g1("ACL_ART_HOME"), g2("ACL_ART_BOOT_IMAGE"),
      g3("ACL_ART_FRAMEWORK_RES"), g4("LD_LIBRARY_PATH");
  RuntimeDirPlan plan;
  plan.env = {{"ACL_ART_HOME", "/rt/art"},
              {"ACL_ART_BOOT_IMAGE", "/rt/fw/boot.art"},
              {"ACL_ART_FRAMEWORK_RES", "/rt/fw/framework-res.apk"}};
  plan.lib_dir = "/rt/art/lib64";
  ::setenv("ACL_ART_HOME", "/elsewhere/art", 1);
  ::unsetenv("ACL_ART_BOOT_IMAGE");
  ::setenv("ACL_ART_FRAMEWORK_RES", "", 1);  // empty counts as unset
  ::setenv("LD_LIBRARY_PATH", "/opt/lib", 1);
  std::vector<std::string> kept;
  runtime_dir_apply(plan, &kept);
  CHECK(std::string(std::getenv("ACL_ART_HOME")) == "/elsewhere/art");
  CHECK(std::string(std::getenv("ACL_ART_BOOT_IMAGE")) == "/rt/fw/boot.art");
  CHECK(std::string(std::getenv("ACL_ART_FRAMEWORK_RES")) ==
        "/rt/fw/framework-res.apk");
  CHECK(kept == std::vector<std::string>{"ACL_ART_HOME"});
  CHECK(std::string(std::getenv("LD_LIBRARY_PATH")) ==
        "/rt/art/lib64:/opt/lib");
  // Applied again (as after the re-exec): the library path is not doubled.
  runtime_dir_apply(plan, nullptr);
  CHECK(std::string(std::getenv("LD_LIBRARY_PATH")) ==
        "/rt/art/lib64:/opt/lib");
}

TEST_CASE("the runtime's zlib goes in front on arm64", "[runtime-dir]") {
  const Staged s("layout=3\narch=x86_64\na4l_rev=abc\n");
  RuntimeDirPlan plan;
  std::string error;
  REQUIRE(runtime_dir_plan(s.dir.string(), "x86_64", plan, error));
  const std::string lib = plan.lib_dir + "/libz-host.so";
  // Not staged: nothing to load, whatever is asked.
  CHECK(runtime_dir_zlib_preload(plan, "aarch64", nullptr).empty());
  CHECK(runtime_dir_zlib_preload(plan, "aarch64", "runtime").empty());
  std::ofstream(lib) << "x";
  CHECK(runtime_dir_zlib_preload(plan, "aarch64", nullptr) == lib);
  CHECK(runtime_dir_zlib_preload(plan, "aarch64", "") == lib);
  CHECK(runtime_dir_zlib_preload(plan, "aarch64", "system").empty());
  // x86_64 keeps the system's unless told.
  CHECK(runtime_dir_zlib_preload(plan, "x86_64", nullptr).empty());
  CHECK(runtime_dir_zlib_preload(plan, "x86_64", "runtime") == lib);
  CHECK(
      runtime_dir_zlib_preload(RuntimeDirPlan{}, "aarch64", "runtime").empty());
}

TEST_CASE("LD_PRELOAD gains and loses one library", "[runtime-dir]") {
  CHECK(preload_with("", "/r/libz-host.so") == "/r/libz-host.so");
  CHECK(preload_with("/a.so:/b.so", "/r/z.so") == "/r/z.so:/a.so:/b.so");
  CHECK(preload_without("/r/z.so", "/r/z.so").empty());
  CHECK(preload_without("/r/z.so:/a.so:/b.so", "/r/z.so") == "/a.so:/b.so");
  // The loader takes spaces too, and an entry that only begins the same stays.
  CHECK(preload_without("/a.so /r/z.so  /r/z.so.1", "/r/z.so") ==
        "/a.so:/r/z.so.1");
  CHECK(preload_without("", "/r/z.so").empty());
  CHECK(preload_without("/a.so", "").size() == 5);
}
