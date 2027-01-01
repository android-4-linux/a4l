// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test code. No GPL-3.0 sources.
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include <sys/stat.h>
#include <unistd.h>

#include "broker/account_owners.h"
#include "broker/broker.h"
#include "broker/installed.h"
#include "broker/launch.h"
#include "broker/sms_keeper.h"
#include "broker/uid_registry.h"
#include "svc/modem/modem_backend.h"

using acl::broker::AccountOwners;
using acl::broker::Launch;
using acl::broker::launch_arg_kept;
using acl::broker::launch_env_kept;
using acl::broker::LaunchRecords;
using acl::broker::UidRegistry;
using acl::broker::valid_account_type;
using acl::broker::valid_launch;
using acl::broker::valid_package;

namespace {

std::filesystem::path scratch() {
  const auto d = std::filesystem::temp_directory_path() /
                 ("a4l-broker-test-" + std::to_string(::getpid()));
  std::filesystem::remove_all(d);
  return d;
}

std::string read_all(const std::filesystem::path& p) {
  std::ifstream in(p);
  std::stringstream s;
  s << in.rdbuf();
  return s.str();
}

}  // namespace

TEST_CASE("broker: package names it keeps", "[broker]") {
  CHECK(valid_package("com.example.app"));
  CHECK(valid_package("org.acl.blink_2"));
  CHECK_FALSE(valid_package(""));
  CHECK_FALSE(valid_package("../etc/passwd"));
  CHECK_FALSE(valid_package("a b"));
  CHECK_FALSE(valid_package("com.example\napp 10001"));
  // A link an app is asked to open.
  using acl::broker::valid_link;
  CHECK(valid_link("market://details?id=com.example.app"));
  CHECK(valid_link("https://example.org/a?b=c#d"));
  CHECK(valid_link("geo:0,0"));
  CHECK_FALSE(valid_link(""));
  CHECK_FALSE(valid_link("details?id=x"));
  CHECK_FALSE(valid_link(":x"));
  CHECK_FALSE(valid_link("market:"));
  CHECK_FALSE(valid_link("9p://x"));
  CHECK_FALSE(valid_link("ma rket://x"));
  CHECK_FALSE(valid_link("market://a b"));
  CHECK_FALSE(valid_link("market://a\nb"));
  CHECK_FALSE(valid_link("x:" + std::string(acl::broker::kMaxLink, 'a')));
  CHECK_FALSE(valid_package(std::string(256, 'a')));
  CHECK(valid_package(std::string(255, 'a')));
}

TEST_CASE("broker: a package keeps its uid", "[broker]") {
  const auto dir = scratch();
  const auto file = dir / "a4l" / "uids";
  {
    UidRegistry r(file.string());
    REQUIRE(r.load());  // no file yet; its directories are made
    CHECK(r.uid_for("com.example.a") == 10001);
    CHECK(r.uid_for("com.example.b") == 10002);
    CHECK(r.uid_for("com.example.a") == 10001);
    CHECK(r.uid_for("bad name") == 0);
  }
  struct stat st{};
  REQUIRE(::stat(file.c_str(), &st) == 0);
  CHECK((st.st_mode & 077) == 0);
  REQUIRE(::stat(file.parent_path().c_str(), &st) == 0);
  CHECK((st.st_mode & 077) == 0);
  CHECK(read_all(file) == "com.example.a 10001\ncom.example.b 10002\n");
  {
    UidRegistry again(file.string());
    REQUIRE(again.load());
    CHECK(again.uid_for("com.example.b") == 10002);
    CHECK(again.uid_for("com.example.c") == 10003);
  }
  std::filesystem::remove_all(dir);
}

TEST_CASE("broker: lines that do not parse are skipped", "[broker]") {
  const auto dir = scratch();
  std::filesystem::create_directories(dir);
  const auto file = dir / "uids";
  std::ofstream(file) << "com.example.a 10005\n"
                      << "garbage\n"
                      << "com.example.b 9999\n"     // below the range
                      << "com.example.c 10005\n"    // uid taken
                      << "com.example.a 10006\n"    // package seen
                      << "com.example.d 10007 x\n"  // more fields
                      << "../x 10008\n";
  UidRegistry r(file.string());
  REQUIRE(r.load());
  CHECK(r.size() == 1);
  CHECK(r.uid_for("com.example.a") == 10005);
  // A new uid comes after the highest kept, never one that was given.
  CHECK(r.uid_for("com.example.b") == 10006);
  std::filesystem::remove_all(dir);
}

TEST_CASE("broker: an account type keeps its owner", "[broker]") {
  const auto dir = scratch();
  std::filesystem::create_directories(dir);
  const auto file = dir / "accounts";
  {
    AccountOwners o(file.string());
    REQUIRE(o.load());  // no file yet
    CHECK(o.owner("com.example").empty());
    CHECK(o.set("com.example", "com.example.a"));
    CHECK(o.set("com.example/work", "com.example.b"));
    CHECK_FALSE(o.set("two words", "com.example.a"));
    CHECK_FALSE(o.set("", "com.example.a"));
    CHECK_FALSE(o.set("line\nbreak", "com.example.a"));
    CHECK_FALSE(o.set("com.other", "bad name"));
  }
  struct stat st{};
  REQUIRE(::stat(file.c_str(), &st) == 0);
  CHECK((st.st_mode & 077) == 0);
  CHECK(read_all(file) ==
        "com.example com.example.a\ncom.example/work com.example.b\n");
  std::ofstream(file, std::ios::app)
      << "com.example com.example.c\nalone\na b c\n";
  AccountOwners again(file.string());
  REQUIRE(again.load());
  CHECK(again.all().size() == 2);
  CHECK(again.owner("com.example") == "com.example.a");
  CHECK(again.set("com.example", "com.example.c"));
  CHECK(again.owner("com.example") == "com.example.c");
  CHECK_FALSE(valid_account_type(std::string(256, 'a')));
  std::filesystem::remove_all(dir);
}

TEST_CASE("broker: a started process does not register rseq", "[broker]") {
  std::vector<std::string> env = {"A=1"};
  acl::broker::without_rseq(&env);
  CHECK(env ==
        std::vector<std::string>{"A=1", "GLIBC_TUNABLES=glibc.pthread.rseq=0"});
  acl::broker::without_rseq(&env);
  CHECK(env.size() == 2);
  env = {"GLIBC_TUNABLES=glibc.malloc.check=1"};
  acl::broker::without_rseq(&env);
  CHECK(env[0] == "GLIBC_TUNABLES=glibc.malloc.check=1:glibc.pthread.rseq=0");
  env = {"GLIBC_TUNABLES=glibc.pthread.rseq=1"};
  acl::broker::without_rseq(&env);
  CHECK(env[0] == "GLIBC_TUNABLES=glibc.pthread.rseq=1");
  env = {"GLIBC_TUNABLES="};
  acl::broker::without_rseq(&env);
  CHECK(env[0] == "GLIBC_TUNABLES=glibc.pthread.rseq=0");
}

TEST_CASE("broker: what a launch record keeps", "[broker]") {
  CHECK(launch_arg_kept("--vm=art"));
  CHECK(launch_arg_kept("--framework=/a:/b"));
  CHECK(launch_arg_kept("--runtime=/opt/rt"));
  CHECK(launch_arg_kept("--verify=off"));
  CHECK_FALSE(launch_arg_kept("app.apk"));  // the APK is its own field
  CHECK_FALSE(launch_arg_kept("--present"));
  CHECK_FALSE(launch_arg_kept("--present-frames=0"));
  CHECK_FALSE(launch_arg_kept("--split=confined"));
  CHECK_FALSE(launch_arg_kept("--net=host"));
  CHECK_FALSE(launch_arg_kept("--background"));
  CHECK_FALSE(launch_arg_kept("--main=com.example.Main"));
  CHECK_FALSE(launch_arg_kept("--service=com.example.S"));
  CHECK_FALSE(
      launch_arg_kept("--process=:conf"));  // the record is the main one

  CHECK(launch_env_kept("ACL_ART_HOME"));
  CHECK(launch_env_kept("ACL_SPLIT_APKS"));  // config splits, not --split
  CHECK(launch_env_kept("ANDROID_ROOT"));
  CHECK(launch_env_kept("LD_LIBRARY_PATH"));
  CHECK(launch_env_kept("LC_ALL"));
  CHECK(launch_env_kept("XDG_DATA_HOME"));
  CHECK_FALSE(launch_env_kept("ACL_APP_UID"));
  CHECK_FALSE(launch_env_kept("ACL_BROKER"));
  CHECK_FALSE(launch_env_kept("ACL_BROKER_FD"));
  CHECK_FALSE(launch_env_kept("ACL_BINDER_LINK_FD"));
  CHECK_FALSE(launch_env_kept("ACL_SPLIT_FD"));
  CHECK_FALSE(launch_env_kept("ACL_RUNTIME_REEXEC"));
  CHECK_FALSE(launch_env_kept("ACL_PROCESS"));
  CHECK_FALSE(launch_env_kept("ACL_TEST_TAP"));
  CHECK_FALSE(launch_env_kept("ACL_TEST_MS"));
  CHECK_FALSE(launch_env_kept("ACL_INTENT_VIEW_URI"));
  CHECK_FALSE(launch_env_kept("ACL_GPU_DUMP"));
  // The broker's own goes to every app it starts.
  CHECK_FALSE(launch_env_kept("ACL_NOTIFY_QUIET_ENTRY"));
  CHECK(acl::broker::launch_env_of_session("ACL_NOTIFY_QUIET_ENTRY"));
  CHECK_FALSE(acl::broker::launch_env_of_session("ACL_AUDIO"));
  CHECK_FALSE(launch_env_kept("XDG_RUNTIME_DIR"));
  CHECK_FALSE(launch_env_kept("PATH"));
  CHECK_FALSE(launch_env_kept("WAYLAND_DISPLAY"));
  CHECK_FALSE(launch_env_kept(""));
  CHECK_FALSE(launch_env_kept("ACL_A=B"));
}

TEST_CASE("broker: a launch record it can write and run", "[broker]") {
  Launch l;
  l.apk = "/apps/a.apk";
  l.args = {"--vm=art"};
  l.env = {"ACL_ART_HOME=/art", "LANG=C"};
  CHECK(valid_launch(l));
  Launch rel = l;
  rel.apk = "a.apk";
  CHECK_FALSE(valid_launch(rel));
  Launch line = l;
  line.args.push_back("--x=a\nenv ACL_EVIL=1");
  CHECK_FALSE(valid_launch(line));
  Launch nul = l;
  nul.apk = std::string("/a\0b", 4);
  CHECK_FALSE(valid_launch(nul));
  Launch unkept = l;
  unkept.env.push_back("ACL_BROKER=/elsewhere");
  CHECK_FALSE(valid_launch(unkept));
  Launch noeq = l;
  noeq.env.push_back("ACL_X");
  CHECK_FALSE(valid_launch(noeq));
  Launch many = l;
  many.args.assign(acl::broker::kMaxLaunchArgs + 1, "--vm=art");
  CHECK_FALSE(valid_launch(many));
}

TEST_CASE("broker: what it takes of an asker's session", "[broker]") {
  using acl::broker::session_env_name;
  CHECK(session_env_name("WAYLAND_DISPLAY"));
  CHECK(session_env_name("DBUS_SESSION_BUS_ADDRESS"));
  CHECK(session_env_name("LANG"));
  // Nothing that changes what code an app it starts runs.
  CHECK_FALSE(session_env_name("LD_PRELOAD"));
  CHECK_FALSE(session_env_name("LD_LIBRARY_PATH"));
  CHECK_FALSE(session_env_name("PATH"));
  CHECK_FALSE(session_env_name("ACL_PACKAGES_DIR"));
  CHECK_FALSE(session_env_name("XDG_DATA_HOME"));
  CHECK_FALSE(session_env_name(""));
}

TEST_CASE("broker: a record another app is started from", "[broker]") {
  acl::broker::Launch l;
  l.apk = "/apps/shop.apk";
  l.args = {"--runtime=/rt", "--vm=art",           "--verify=require",
            "--signer=ab12", "--ivi-surface-id=7", "--classpath=/x.jar",
            "--cache=/c",    "--framework=/f.jar", "--verifyx=1",
            "--runtime"};
  l.env = {"ACL_SPLIT_APKS=/a:/b", "ACL_IVI_SURFACE_ID=7",
           "ACL_DENSITY_DPI=240", "XDG_DATA_HOME=/d", "ACL_MEDIA_SERVICE=x"};
  acl::broker::Launch own = l;
  acl::broker::inherit_launch(&l);
  // The runtime and the checking of APKs are the session's; the pin, the
  // surface and the paths were that app's.
  CHECK(l.args == std::vector<std::string>{"--runtime=/rt", "--vm=art",
                                           "--verify=require",
                                           "--framework=/f.jar", "--runtime"});
  CHECK(l.env ==
        std::vector<std::string>{"ACL_DENSITY_DPI=240", "XDG_DATA_HOME=/d"});
  acl::broker::without_own_env(&own);
  CHECK(own.args.size() == 10);
  CHECK(own.env == l.env);
}

TEST_CASE("broker: a record has the WebView the run was given", "[broker]") {
  // As a run registers that chose the installed one.
  using Env = std::vector<std::string>;
  acl::broker::Launch l;
  l.env = {"LANG=C", "ACL_WEBVIEW_APK=/packages/w/7/base.apk"};
  acl::broker::keep_given_webview(nullptr, &l);  // it did not choose
  CHECK(l.env == Env{"LANG=C", "ACL_WEBVIEW_APK=/packages/w/7/base.apk"});
  acl::broker::keep_given_webview("/given.apk", &l);
  CHECK(l.env == Env{"LANG=C", "ACL_WEBVIEW_APK=/given.apk"});
  acl::broker::keep_given_webview("", &l);  // it was given none
  CHECK(l.env == Env{"LANG=C"});
}

TEST_CASE("broker: a variable set for one run is not inherited", "[broker]") {
  acl::broker::Launch l;
  l.apk = "/apps/shop.apk";
  l.env = {"ACL_ART_HOME=/art",   "ACL_ALLOW_DEVICES=camera,microphone",
           "ACL_FULLSCREEN=1",    "ACL_IME_DIAG=1",
           "ACL_APK_VERIFY=full", "ACL_BACKGROUND_CORE=1",
           "ACL_APK_SIGNER=ab12", "ACL_NOT_YET_MADE=1",
           "LANG=en_US.UTF-8",    "ANDROID_DATA=/d"};
  // Without this one the framework's native methods are not there, and
  // compiled code is not used.
  CHECK(acl::broker::launch_env_inherited("ACL_ART_NATIVE"));
  acl::broker::inherit_launch(&l);
  CHECK(l.env ==
        std::vector<std::string>{"ACL_ART_HOME=/art", "ACL_APK_VERIFY=full",
                                 "LANG=en_US.UTF-8", "ANDROID_DATA=/d"});
}

TEST_CASE("broker: an inherited launch has the session's sound", "[broker]") {
  acl::broker::Launch l;
  l.env = {"ACL_AUDIO=null", "ACL_ALSA_MIXER=old", "ACL_DENSITY_DPI=240"};
  acl::broker::Launch silent = l;
  acl::broker::session_sound(
      {"PATH=/bin", "ACL_AUDIO=alsa", "ACL_ALSA_DEVICE=pulse"}, &l);
  CHECK(l.env == std::vector<std::string>{"ACL_DENSITY_DPI=240",
                                          "ACL_AUDIO=alsa",
                                          "ACL_ALSA_DEVICE=pulse"});
  // A session that names no output changes nothing.
  const auto before = silent.env;
  acl::broker::session_sound({"PATH=/bin", "ACL_ALSA_DEVICE=x"}, &silent);
  CHECK(silent.env == before);
}

TEST_CASE("broker: a record with no sound output has the session's",
          "[broker]") {
  const std::vector<std::string> session = {"PATH=/bin", "ACL_AUDIO=pipewire"};
  acl::broker::Launch l;
  l.env = {"LANG=C"};
  acl::broker::recorded_sound(session, &l);
  CHECK(l.env == std::vector<std::string>{"LANG=C", "ACL_AUDIO=pipewire"});
  // One the app was run with is its own.
  l.env = {"ACL_AUDIO=null", "LANG=C"};
  acl::broker::recorded_sound(session, &l);
  CHECK(l.env == std::vector<std::string>{"ACL_AUDIO=null", "LANG=C"});
}

TEST_CASE("broker: launch records are kept per package", "[broker]") {
  const auto dir = scratch() / "launch";
  const LaunchRecords records(dir.string());
  Launch l;
  l.apk = "/apps/a.apk";
  l.args = {"--vm=art", "--verify=off"};
  l.env = {"ACL_ART_HOME=/art"};
  REQUIRE(records.save("com.example.a", l));
  struct stat st{};
  REQUIRE(::stat(dir.c_str(), &st) == 0);
  CHECK((st.st_mode & 077) == 0);
  REQUIRE(::stat((dir / "com.example.a").c_str(), &st) == 0);
  CHECK((st.st_mode & 077) == 0);
  CHECK(read_all(dir / "com.example.a") ==
        "apk /apps/a.apk\narg --vm=art\narg --verify=off\n"
        "env ACL_ART_HOME=/art\n");
  CHECK_FALSE(std::filesystem::exists(dir / "com.example.a.new"));

  Launch got;
  REQUIRE(records.load("com.example.a", got));
  CHECK(got.apk == l.apk);
  CHECK(got.args == l.args);
  CHECK(got.env == l.env);

  // A second save replaces the first.
  l.args = {"--vm=art"};
  REQUIRE(records.save("com.example.a", l));
  REQUIRE(records.load("com.example.a", got));
  CHECK(got.args == l.args);

  CHECK_FALSE(records.load("com.example.none", got));
  CHECK_FALSE(records.save("../x", l));
  CHECK_FALSE(records.load("../x", got));
  Launch bad = l;
  bad.apk = "a.apk";
  CHECK_FALSE(records.save("com.example.b", bad));
  CHECK_FALSE(std::filesystem::exists(dir / "com.example.b"));

  // A record changed on disk to something a4l would not write is not run.
  std::ofstream(dir / "com.example.c")
      << "apk /apps/c.apk\nenv ACL_BROKER=/x\n";
  CHECK_FALSE(records.load("com.example.c", got));
  std::ofstream(dir / "com.example.d") << "apk /apps/d.apk\nrun rm -rf /\n";
  CHECK_FALSE(records.load("com.example.d", got));
  std::ofstream(dir / "com.example.e") << "arg --vm=art\n";  // no apk
  CHECK_FALSE(records.load("com.example.e", got));
  std::filesystem::remove_all(dir.parent_path());
}

TEST_CASE("broker: what the package directory has installed", "[broker]") {
  using acl::broker::installed_apk;
  using acl::broker::installed_packages;
  const auto d = scratch();
  const auto put = [&](const std::string& rel) {
    std::filesystem::create_directories((d / rel).parent_path());
    std::ofstream(d / rel) << "x";
  };
  // Two versions, the newer by number and not by name; one half made.
  put("com.a.b/9/base.apk");
  put("com.a.b/9/package.properties");
  put("com.a.b/10/base.apk");
  put("com.a.b/10/package.properties");
  put("com.a.b/11/base.apk");  // no description: not an installed version
  put("com.a.b/.12.5.new/base.apk");
  put("com.a.b/012/base.apk");
  put("com.a.b/012/package.properties");
  CHECK(installed_apk(d.string(), "com.a.b") ==
        (d / "com.a.b/10/base.apk").string());
  // Nothing installed, an invalid name, no directory.
  put("com.c.d/1/package.properties");
  put(".incoming.5/1/base.apk");
  put(".incoming.5/1/package.properties");
  CHECK(installed_apk(d.string(), "com.c.d").empty());
  CHECK(installed_apk(d.string(), ".incoming.5").empty());
  put("nodot/1/base.apk");
  put("nodot/1/package.properties");
  CHECK(installed_apk(d.string(), "nodot").empty());
  CHECK(installed_apk(d.string(), "../com.a.b").empty());
  CHECK(installed_apk("", "com.a.b").empty());
  // A base that is a link is not taken.
  put("com.e.f/1/package.properties");
  std::filesystem::create_symlink(d / "com.a.b/10/base.apk",
                                  d / "com.e.f/1/base.apk");
  CHECK(installed_apk(d.string(), "com.e.f").empty());
  put("com.g.h/3/base.apk");
  put("com.g.h/3/package.properties");
  CHECK(installed_packages(d.string(), 16) ==
        std::vector<std::string>{"com.a.b", "com.g.h"});
  CHECK(installed_packages(d.string(), 1) ==
        std::vector<std::string>{"com.a.b"});
  CHECK(installed_packages((d / "none").string(), 16).empty());
  // The splits beside a base: files named as splits are, sorted.
  put("com.g.h/3/split_config.en.apk");
  put("com.g.h/3/split_abi.apk");
  put("com.g.h/3/split_.txt");
  put("com.g.h/3/other.apk");
  put("com.g.h/3/split_a:b.apk");
  std::filesystem::create_symlink(d / "com.g.h/3/base.apk",
                                  d / "com.g.h/3/split_link.apk");
  using acl::broker::installed_splits;
  CHECK(installed_splits((d / "com.g.h/3/base.apk").string()) ==
        (d / "com.g.h/3/split_abi.apk").string() + ":" +
            (d / "com.g.h/3/split_config.en.apk").string());
  CHECK(installed_splits((d / "com.a.b/10/base.apk").string()).empty());
  CHECK(installed_splits("base.apk").empty());
  // Who installed it, and its removal: every version, and nothing left over.
  using acl::broker::installed_installer;
  using acl::broker::remove_installed;
  std::ofstream(d / "com.a.b/10/package.properties")
      << "package=com.a.b\nversionCode=10\ninstaller=com.shop\nfiles=base."
         "apk\n";
  CHECK(installed_installer(d.string(), "com.a.b") == "com.shop");
  CHECK(installed_installer(d.string(), "com.g.h").empty());
  CHECK(installed_installer(d.string(), "com.c.d").empty());
  CHECK_FALSE(remove_installed(d.string(), "com.c.d"));  // not installed
  CHECK_FALSE(remove_installed(d.string(), "../com.a.b"));
  CHECK(remove_installed(d.string(), "com.a.b"));
  CHECK_FALSE(std::filesystem::exists(d / "com.a.b"));
  for (const auto& e : std::filesystem::directory_iterator(d))
    CHECK(e.path().filename().string().rfind(".incoming.gone.", 0) != 0);
  // Google's WebView: only as Google signed it, and only one that can be read.
  using acl::broker::newest_webview;
  CHECK(newest_webview(d.string(), "/given.apk", "x86_64") == "/given.apk");
  put("com.google.android.webview/7/base.apk");
  put("com.google.android.webview/7/package.properties");
  CHECK(newest_webview(d.string(), "/given.apk", "x86_64") == "/given.apk");
  std::ofstream(d / "com.google.android.webview/7/package.properties")
      << "signer=6faf3c4140407473400934d117815a21af1cfefc5c0bee61c858bc3d72ba6f"
         "e5\n";
  CHECK(newest_webview(d.string(), "/given.apk", "x86_64") == "/given.apk");
  CHECK(newest_webview(d.string(), "", "x86_64").empty());
  CHECK(remove_installed(d.string(), "com.google.android.webview"));
  // Set aside only: out of the directory at once, and the caller's to delete
  // under a name an install sweeps away.
  using acl::broker::set_aside_installed;
  const std::string aside = set_aside_installed(d.string(), "com.g.h");
  CHECK(aside.rfind((d / ".incoming.gone.com.g.h.").string(), 0) == 0);
  CHECK(std::filesystem::exists(aside + "/3/base.apk"));
  CHECK(installed_apk(d.string(), "com.g.h").empty());
  CHECK(set_aside_installed(d.string(), "com.g.h").empty());
  std::filesystem::rename(aside, d / "com.g.h");
  CHECK(installed_apk(d.string(), "com.a.b").empty());
  CHECK(installed_packages(d.string(), 16) ==
        std::vector<std::string>{"com.g.h"});
  std::filesystem::remove_all(d);
}

// The SMS the broker keeps for the default SMS app (#695): a file each, the
// user's alone, under a name that sorts by when it came.
TEST_CASE("broker: an SMS is kept in a file of the user's", "[broker]") {
  using acl::broker::keep_sms;
  char tmpl[] = "/tmp/a4l-kept-XXXXXX";
  REQUIRE(::mkdtemp(tmpl) != nullptr);
  const std::filesystem::path top(tmpl);
  const std::filesystem::path d = top / "a4l/telephony/kept";
  const acl::modem::Sms one{"+15550123", "first\nof two lines",
                            "2026-03-04T05:06:07Z"};
  REQUIRE(keep_sms(d.string(), one));
  REQUIRE(keep_sms(d.string(), {"Shop", "second", ""}));
  struct stat st{};
  REQUIRE(::stat(d.c_str(), &st) == 0);
  CHECK((st.st_mode & 0777) == 0700);
  std::vector<std::filesystem::path> files;
  for (const auto& e : std::filesystem::directory_iterator(d))
    files.push_back(e.path());
  std::sort(files.begin(), files.end());
  REQUIRE(files.size() == 2);  // and no part-written one beside them
  for (const auto& f : files) {
    CHECK(f.extension() == ".sms");
    REQUIRE(::stat(f.c_str(), &st) == 0);
    CHECK((st.st_mode & 0777) == 0600);
  }
  const auto read = [](const std::filesystem::path& f) {
    std::ostringstream s;
    s << std::ifstream(f).rdbuf();
    return s.str();
  };
  // In the order they came; the text is last, so it may have line feeds.
  CHECK(read(files[0]) ==
        "+15550123\n2026-03-04T05:06:07Z\nfirst\nof two lines");
  CHECK(read(files[1]) == "Shop\n\nsecond");
  // Not kept: no text, a number or a time that would read as two fields, a
  // text past any message, a directory that is not a path, a full directory.
  CHECK_FALSE(keep_sms(d.string(), {"+1555", "", "t"}));
  CHECK_FALSE(keep_sms(d.string(), {"+1555\n0", "x", "t"}));
  CHECK_FALSE(keep_sms(d.string(), {"+1555", "x", "t\nu"}));
  CHECK_FALSE(
      keep_sms(d.string(), {"+1555", std::string(65 * 1024, 'x'), "t"}));
  CHECK_FALSE(keep_sms("", one));
  CHECK_FALSE(keep_sms("kept", one));
  CHECK_FALSE(keep_sms(d.string(), one, 2));
  CHECK(keep_sms(d.string(), one, 3));
  std::filesystem::remove_all(top);
}

// What the notification for a kept SMS says: whom it is from.
TEST_CASE("broker: the SMS notification names the sender", "[broker]") {
  using acl::broker::sms_notice;
  using acl::broker::sms_sender;
  CHECK(sms_sender("+15555550123") == "(555) 555-0123");
  CHECK(sms_sender("5555550123") == "(555) 555-0123");
  // Not a North American number: as it came.
  CHECK(sms_sender("+445555550123") == "+445555550123");
  CHECK(sms_sender("+1555555012") == "+1555555012");
  CHECK(sms_sender("+1555555012x") == "+1555555012x");
  CHECK(sms_sender("12345") == "12345");
  CHECK(sms_sender("Shop") == "Shop");
  CHECK(sms_sender("").empty());
  CHECK(sms_notice("(555) 555-0123") == "Message from (555) 555-0123");
  CHECK(sms_notice("Shop") == "Message from Shop");
  CHECK(sms_notice("") == "New text message");
  // The conversation a click opens: only for a phone number.
  using acl::broker::sms_link;
  CHECK(sms_link("+15555550123") == "sms:+15555550123");
  CHECK(sms_link("12345") == "sms:12345");
  CHECK(sms_link("Shop").empty());
  CHECK(sms_link("+1 555").empty());
  CHECK(sms_link("+").empty());
  CHECK(sms_link("").empty());
}
