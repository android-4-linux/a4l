// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l tests. No GPL-3.0 sources.
//
// svc/permission: reading the store's answer, the ACL_ALLOW_DEVICES list, and
// how long an answer is kept.

#include <catch2/catch_test_macros.hpp>

#include <stdlib.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include "svc/permission/access_dialog.h"
#include "svc/permission/permission_store.h"

namespace {

using acl::permission::Access;
using acl::permission::decode;
using acl::permission::DeviceAccess;
using acl::permission::listed;
using std::chrono::milliseconds;

}  // namespace

TEST_CASE("permission: the store's answer", "[permission]") {
  CHECK(decode({}) == Access::kUnset);
  CHECK(decode({"yes"}) == Access::kYes);
  CHECK(decode({"no"}) == Access::kNo);
  CHECK(decode({"ask"}) == Access::kAsk);
  CHECK(decode({"YES"}) == Access::kNo);
  CHECK(decode({""}) == Access::kNo);
  CHECK(decode({"yes", "no"}) == Access::kNo);
}

TEST_CASE("permission: the allow list", "[permission]") {
  CHECK(listed("microphone", "microphone"));
  CHECK(listed("camera,microphone", "microphone"));
  CHECK(listed(" camera , microphone ", "microphone"));
  CHECK_FALSE(listed("", "microphone"));
  CHECK_FALSE(listed("camera", "microphone"));
  CHECK_FALSE(listed("microphones", "microphone"));
  CHECK_FALSE(listed("micro,phone", "microphone"));
  CHECK_FALSE(listed(",,", "microphone"));
  CHECK_FALSE(listed("microphone", ""));
}

TEST_CASE("permission: only yes allows", "[permission]") {
  for (const Access a : {Access::kUnset, Access::kNo, Access::kAsk,
                         Access::kUnavailable, Access::kYes}) {
    DeviceAccess access(
        "", [a](const std::string&, const std::string&) { return a; });
    CHECK(access.allowed("microphone", "com.example") == (a == Access::kYes));
  }
}

TEST_CASE("permission: Play services has the position unless it is denied",
          "[permission]") {
  for (const Access a : {Access::kUnset, Access::kNo, Access::kAsk,
                         Access::kUnavailable, Access::kYes}) {
    DeviceAccess access(
        "", [a](const std::string&, const std::string&) { return a; });
    const bool may = a == Access::kYes || a == Access::kUnset;
    CHECK(access.allowed("location", "com.google.android.gms") == may);
    CHECK(access.allowed("location-exact", "com.google.android.gms") == may);
    CHECK(access.allowed("nearby", "com.google.android.gms") == may);
    CHECK(access.allowed("phone-state", "com.google.android.gms") == may);
    CHECK(access.allowed("camera", "com.google.android.gms") ==
          (a == Access::kYes));
    // Installing: the Play Store and Play services, and no other app.
    CHECK(access.allowed("install-apps", "com.android.vending") == may);
    CHECK(access.allowed("install-apps", "com.google.android.gms") == may);
    CHECK(access.allowed("install-apps", "com.example") == (a == Access::kYes));
    CHECK(access.allowed("camera", "com.android.vending") ==
          (a == Access::kYes));
    CHECK(access.allowed("nearby", "com.example") == (a == Access::kYes));
    CHECK(access.allowed("location", "com.google.android.gms.x") ==
          (a == Access::kYes));
  }
}

TEST_CASE("permission: notifications are on unless turned off",
          "[permission]") {
  for (const Access a : {Access::kUnset, Access::kNo, Access::kAsk,
                         Access::kUnavailable, Access::kYes}) {
    DeviceAccess access(
        "", [a](const std::string&, const std::string&) { return a; });
    CHECK(access.allowed("notification", "com.example") == (a != Access::kNo));
    CHECK(access.allowed("microphone", "com.example") == (a == Access::kYes));
  }
}

TEST_CASE("permission: each device's entry in the store", "[permission]") {
  using acl::permission::store_key;
  using Key = std::pair<std::string, std::string>;
  CHECK(store_key("notification") == Key{"notifications", "notification"});
  CHECK(store_key("location-exact") == Key{"location", "location"});
  CHECK(store_key("location") == Key{"location", "location"});
  CHECK(store_key("camera") == Key{"devices", "camera"});
  CHECK(store_key("sms-send") == Key{"devices", "sms-send"});
  CHECK(store_key("nearby") == Key{"devices", "nearby"});
  CHECK(store_key("phone-state") == Key{"devices", "phone-state"});
}

TEST_CASE("permission: the allow list needs no store", "[permission]") {
  int calls = 0;
  DeviceAccess access("microphone",
                      [&calls](const std::string&, const std::string&) {
                        ++calls;
                        return Access::kNo;
                      });
  CHECK(access.allowed("microphone", "com.example"));
  CHECK_FALSE(access.allowed("camera", "com.example"));
  CHECK_FALSE(access.allowed("microphone", ""));
  CHECK_FALSE(access.allowed("", "com.example"));
  CHECK(calls == 1);
}

TEST_CASE("permission: an answer is kept for a second", "[permission]") {
  DeviceAccess::Clock::time_point now{};
  int calls = 0;
  Access answer = Access::kNo;
  DeviceAccess access(
      "",
      [&](const std::string&, const std::string&) {
        ++calls;
        return answer;
      },
      [&now] { return now; });

  CHECK_FALSE(access.allowed("microphone", "com.example"));
  answer = Access::kYes;
  now += milliseconds(999);
  CHECK_FALSE(access.allowed("microphone", "com.example"));
  CHECK(calls == 1);
  now += milliseconds(1);
  CHECK(access.allowed("microphone", "com.example"));
  CHECK(calls == 2);

  // Another app and another device are their own questions.
  answer = Access::kNo;
  CHECK_FALSE(access.allowed("microphone", "com.other"));
  CHECK_FALSE(access.allowed("camera", "com.example"));
  CHECK(access.allowed("microphone", "com.example"));
  CHECK(calls == 4);
}

TEST_CASE("permission: a missing store is asked again after thirty seconds",
          "[permission]") {
  DeviceAccess::Clock::time_point now{};
  int calls = 0;
  Access answer = Access::kUnavailable;
  DeviceAccess access(
      "",
      [&](const std::string&, const std::string&) {
        ++calls;
        return answer;
      },
      [&now] { return now; });

  CHECK_FALSE(access.allowed("microphone", "com.example"));
  answer = Access::kYes;
  now += std::chrono::seconds(29);
  CHECK_FALSE(access.allowed("microphone", "com.example"));
  CHECK(calls == 1);
  now += std::chrono::seconds(1);
  CHECK(access.allowed("microphone", "com.example"));
  CHECK(calls == 2);
}

namespace {

// Portal files in a directory of their own.
struct Portals {
  std::filesystem::path root;
  Portals() {
    std::string t =
        (std::filesystem::temp_directory_path() / "a4l-portals-XXXXXX")
            .string();
    REQUIRE(::mkdtemp(t.data()) != nullptr);
    root = t;
    std::filesystem::create_directories(root / "portals");
  }
  ~Portals() {
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
  }
  void write(const std::string& name, const std::string& text) const {
    std::ofstream(root / name) << text;
  }
  void backend(const std::string& id,
               const std::string& interfaces,
               const std::string& use_in) const {
    write("portals/" + id + ".portal", "[portal]\nDBusName=bus." + id +
                                           "\nInterfaces=" + interfaces +
                                           "\nUseIn=" + use_in + "\n");
  }
  std::string pick(const char* desktops) const {
    return acl::permission::access_backend(
        {{root.string()}, {(root / "portals").string()}}, desktops);
  }
};
constexpr const char* kBoth =
    "org.freedesktop.impl.portal.Account;org.freedesktop.impl.portal.Access;";

}  // namespace

TEST_CASE("permission: the desktop's dialog", "[permission]") {
  const Portals p;
  CHECK(p.pick("GNOME").empty());
  p.backend("gnome", kBoth, "gnome");
  p.backend("gtk", kBoth, "gnome");
  p.backend("kde", kBoth, "KDE");
  p.backend("wlr", "org.freedesktop.impl.portal.ScreenCast;", "sway");

  // No configuration: where the backend says it is for.
  CHECK(p.pick("KDE") == "bus.kde");
  CHECK(p.pick("ubuntu:GNOME") == "bus.gnome");
  CHECK(p.pick("sway").empty());
  CHECK(p.pick("").empty());

  p.write("sway-portals.conf", "[preferred]\ndefault=wlr;gtk\n");
  CHECK(p.pick("sway") == "bus.gtk");  // wlr has no dialog
  p.write("sway-portals.conf",
          "# none here\n[preferred]\ndefault=gtk\n"
          "org.freedesktop.impl.portal.Access=none\n");
  CHECK(p.pick("sway").empty());
  p.write("portals.conf",
          "[other]\ndefault=gtk\n[preferred]\ndefault = kde;\n");
  CHECK(p.pick("sway").empty());  // its own file goes first
  CHECK(p.pick("GNOME") == "bus.kde");
  p.write("portals.conf", "[preferred]\ndefault=*\n");
  CHECK(p.pick("GNOME") == "bus.gnome");
  p.write("portals.conf", "[preferred]\ndefault=missing\n");
  CHECK(p.pick("GNOME").empty());
}

TEST_CASE("permission: the app's name in the dialog", "[permission]") {
  using acl::permission::dialog_name;
  CHECK(dialog_name("Maps", "com.maps") == "Maps");
  CHECK(dialog_name("a\nb\tc\x7f", "com.maps") == "abc");
  CHECK(dialog_name("<b>Maps</b>", "com.maps") == "bMaps/b");
  CHECK(dialog_name("", "com.maps") == "com.maps");
  CHECK(dialog_name(" \n ", "com.maps") == "com.maps");
  CHECK(dialog_name(std::string(500, 'x'), "com.maps").size() == 64);
  // 63 bytes and a character of two: not cut in the middle.
  CHECK(dialog_name(std::string(63, 'x') + "\xc3\xa9", "com.maps") ==
        std::string(63, 'x'));
}

TEST_CASE("permission: the user is asked once", "[permission]") {
  using acl::permission::Answer;
  Access has = Access::kUnset;
  Answer answer = Answer::kNone;
  int asked = 0;
  int stored = 0;
  bool refused = false;
  const acl::permission::Asker asker{
      [&](const std::string&, const std::string&) { return has; },
      [&](const std::string&, const std::string&, const std::string&) {
        ++asked;
        return answer;
      },
      [&](const std::string&, const std::string&, bool allow) {
        ++stored;
        has = allow ? Access::kYes : Access::kNo;
        return true;
      },
      [&](const std::string&, const std::string&) { return refused; },
      [&](const std::string&, const std::string&, bool r) { refused = r; }};
  const auto ask = [&](bool refused_only = false) {
    return acl::permission::ask(asker, "microphone", "com.example", "Example",
                                refused_only);
  };

  CHECK_FALSE(ask());  // closed without an answer: asked again next time
  CHECK((asked == 1 && stored == 0 && !refused));
  CHECK_FALSE(ask(true));  // the settings page: nothing was refused
  CHECK(asked == 1);
  answer = Answer::kDenied;
  CHECK_FALSE(ask());  // the first no: asked once more
  CHECK((asked == 2 && stored == 0 && refused));
  answer = Answer::kNone;
  CHECK_FALSE(ask());  // closed: not the second no
  CHECK((asked == 3 && stored == 0 && refused));
  answer = Answer::kDenied;
  CHECK_FALSE(ask());  // the second: final
  CHECK_FALSE(ask());
  CHECK((asked == 4 && stored == 1 && !refused && has == Access::kNo));
  CHECK_FALSE(ask(true));  // asked on the settings page, and still no
  CHECK((asked == 5 && stored == 1 && !refused && has == Access::kNo));
  answer = Answer::kGranted;
  CHECK(ask(true));
  CHECK(ask());
  CHECK((asked == 6 && stored == 2 && has == Access::kYes));
  has = Access::kUnset;
  refused = true;
  CHECK(ask());  // a yes after the first no clears it
  CHECK((asked == 7 && stored == 3 && !refused));
  asked = 3;
  stored = 2;

  has = Access::kAsk;  // each time, and the entry stays
  CHECK(ask());
  CHECK(ask());
  CHECK((asked == 5 && stored == 2));
  has = Access::kUnavailable;
  CHECK_FALSE(ask());
  CHECK(asked == 5);

  // Accounts: one no is final, and the settings page asks again.
  const auto accounts = [&](bool refused_only = false) {
    return acl::permission::ask(asker, "accounts", "com.example", "Example",
                                refused_only);
  };
  has = Access::kUnset;
  answer = Answer::kNone;
  CHECK_FALSE(accounts());
  CHECK((asked == 6 && has == Access::kUnset));
  answer = Answer::kDenied;
  CHECK_FALSE(accounts());
  CHECK_FALSE(accounts());
  CHECK((asked == 7 && has == Access::kNo && !refused));
  answer = Answer::kGranted;
  CHECK(accounts(true));
  CHECK((asked == 8 && has == Access::kYes));
}

TEST_CASE("permission: an answer counts at once", "[permission]") {
  Access has = Access::kAsk;
  DeviceAccess access(
      "", [&](const std::string&, const std::string&) { return has; });
  CHECK_FALSE(access.allowed("microphone", "com.example"));
  access.answered("microphone", "com.example", true);
  CHECK(access.allowed("microphone", "com.example"));
  CHECK_FALSE(access.allowed("camera", "com.example"));
  has = Access::kNo;  // set by hand meanwhile
  access.answered("camera", "com.example", false);
  access.answered("microphone", "com.example", true);
  CHECK_FALSE(access.allowed("microphone", "com.example"));
}

TEST_CASE("permission: location's accuracies", "[permission]") {
  using acl::permission::decode_location;
  const auto all = [](const std::vector<std::string>& entry) {
    std::string s;
    for (const char* d :
         {"location", "location-city", "location-area", "location-exact"})
      s += std::string(s.empty() ? "" : " ") +
           acl::permission::name(decode_location(d, entry));
    return s;
  };
  CHECK(all({"NONE", "0"}) == "no no no no");
  CHECK(all({"COUNTRY", "0"}) == "yes no no no");
  CHECK(all({"CITY", "0"}) == "yes yes no no");
  CHECK(all({"NEIGHBORHOOD", "0"}) == "yes yes yes no");
  CHECK(all({"STREET", "0"}) == "yes yes yes no");
  CHECK(all({"EXACT", "123"}) == "yes yes yes yes");
  CHECK(all({"exact", "0"}) == "no no no no");
  CHECK(all({"EXACT"}) == "unset unset unset unset");
  CHECK(all({}) == "unset unset unset unset");
  CHECK(decode_location("camera", {"EXACT", "0"}) == Access::kNo);

  // One entry: an answer about one accuracy is an answer about all.
  std::vector<std::string> entry;
  DeviceAccess access("", [&](const std::string& d, const std::string&) {
    return decode_location(d, entry);
  });
  CHECK_FALSE(access.allowed("location", "com.example"));
  CHECK_FALSE(access.allowed("location-exact", "com.example"));
  entry = {"NEIGHBORHOOD", "0"};
  access.answered("location", "com.example", true);
  CHECK(access.allowed("location", "com.example"));
  CHECK_FALSE(access.allowed("location-exact", "com.example"));
  DeviceAccess listed("location", [](const std::string&, const std::string&) {
    return Access::kNo;
  });
  CHECK(listed.allowed("location-exact", "com.example"));
  CHECK_FALSE(listed.allowed("camera", "com.example"));
}

TEST_CASE("permission: the apps a changed store entry names", "[permission]") {
  using acl::permission::changed_apps;
  using acl::permission::StoreEntry;
  const StoreEntry before{
      {"com.a", {"yes"}}, {"com.b", {"no"}}, {"com.c", {"yes"}}};
  CHECK(changed_apps(before, before).empty());
  // One answer changed, one app gone, one new.
  const StoreEntry after{
      {"com.a", {"yes"}}, {"com.b", {"yes"}}, {"com.d", {"no"}}};
  CHECK(changed_apps(before, after) ==
        std::vector<std::string>{"com.b", "com.c", "com.d"});
  // The first change seen names every app of the entry; a deleted entry, those
  // it had.
  CHECK(changed_apps({}, before) ==
        std::vector<std::string>{"com.a", "com.b", "com.c"});
  CHECK(changed_apps(before, {}) ==
        std::vector<std::string>{"com.a", "com.b", "com.c"});
}

TEST_CASE("permission: a change outside the process is seen at once",
          "[permission]") {
  int calls = 0;
  acl::permission::Access now = acl::permission::Access::kNo;
  acl::permission::DeviceAccess access(
      "", [&](const std::string&, const std::string&) {
        ++calls;
        return now;
      });
  CHECK_FALSE(access.allowed("camera", "com.a"));
  now = acl::permission::Access::kYes;
  CHECK_FALSE(access.allowed("camera", "com.a"));  // the kept answer
  access.changed("com.b");
  CHECK_FALSE(access.allowed("camera", "com.a"));  // another app's change
  access.changed("com.a");
  CHECK(access.allowed("camera", "com.a"));
  CHECK(calls == 2);
}
