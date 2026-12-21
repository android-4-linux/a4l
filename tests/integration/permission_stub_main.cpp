// SPDX-License-Identifier: Apache-2.0
// Provenance: original test helper; the XDG permission store D-Bus interface
// (org.freedesktop.impl.portal.PermissionStore, xdg-desktop-portal
// documentation); sdbus-c++ usage after jwinarske/sdbus-cpp-examples
// (Apache-2.0). No GPL-3.0 sources.
//
// A stand-in permission store for run_permission_test.py. It owns
// org.freedesktop.impl.portal.PermissionStore on the session bus it is started
// on and answers GetPermission for the devices table: "yes" once the file named
// on its command line exists, no entry before that, and never an entry for
// sms-send. Notifications are "no" until then and "yes" after. It prints each
// call.
//
// With a second argument, the answers of the user, it is the desktop's dialog
// too (org.freedesktop.impl.portal.Access on the name a4l.test.Dialog), and the
// store has what SetPermission put there and nothing else. The answers are
// responses, "01" for one that allows and then one that denies; after the last
// one a dialog is closed without an answer.
#include <sdbus-c++/sdbus-c++.h>

#include <unistd.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

namespace {

constexpr const char* kService = "org.freedesktop.impl.portal.PermissionStore";
constexpr const char* kPath = "/org/freedesktop/impl/portal/PermissionStore";
constexpr const char* kIface = "org.freedesktop.impl.portal.PermissionStore";

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2 && argc != 3) {
    std::fprintf(stderr, "usage: acl-permission-stub <grant file> [answers]\n");
    return 2;
  }
  const std::string grant = argv[1];
  auto conn = sdbus::createSessionBusConnection(sdbus::ServiceName{kService});
  auto object = sdbus::createObject(*conn, sdbus::ObjectPath{kPath});

  const bool dialog = argc == 3;
  std::string answers = dialog ? argv[2] : "";
  std::map<std::string, std::vector<std::string>> stored;

  // The store's Changed signal: the entry, with every app's answer in it.
  std::function<void(const std::string&, const std::string&)> changed =
      [](const std::string&, const std::string&) {};
  auto set = [&stored, &changed](const std::string& table, bool create,
                                 const std::string& id, const std::string& app,
                                 const std::vector<std::string>& permissions) {
    std::printf("STUB: set %s %s %s %s create=%d\n", table.c_str(), id.c_str(),
                app.c_str(), permissions.empty() ? "-" : permissions[0].c_str(),
                create);
    std::fflush(stdout);
    stored[table + " " + id + " " + app] = permissions;
    changed(table, id);
  };
  auto remove = [&stored, &changed](const std::string& table,
                                    const std::string& id,
                                    const std::string& app) {
    std::printf("STUB: delete %s %s %s\n", table.c_str(), id.c_str(),
                app.c_str());
    std::fflush(stdout);
    stored.erase(table + " " + id + " " + app);
    changed(table, id);
  };
  auto access = [&answers](const sdbus::ObjectPath&, const std::string& app,
                           const std::string& parent, const std::string& title,
                           const std::string& subtitle, const std::string& body,
                           const std::map<std::string, sdbus::Variant>&)
      -> std::tuple<std::uint32_t, std::map<std::string, sdbus::Variant>> {
    // A user takes a while.
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    std::uint32_t response = 2;
    if (!answers.empty()) {
      response = static_cast<std::uint32_t>(answers[0] - '0');
      answers.erase(0, 1);
    }
    std::printf("STUB: parent \"%s\"\n", parent.c_str());
    std::printf("STUB: dialog %s | %s | %s | %s -> %u\n", app.c_str(),
                title.c_str(), subtitle.c_str(), body.c_str(), response);
    std::fflush(stdout);
    return {response, {}};
  };

  auto get = [&](const std::string& table, const std::string& id,
                 const std::string& app) -> std::vector<std::string> {
    // Notifications: off until the grant file is there, then on.
    if (table == "notifications" && !dialog) {
      const bool on = ::access(grant.c_str(), F_OK) == 0;
      std::printf("STUB: get %s %s %s -> %s\n", table.c_str(), id.c_str(),
                  app.c_str(), on ? "yes" : "no");
      std::fflush(stdout);
      return {on ? "yes" : "no"};
    }
    if (table != "devices" && !dialog) {
      throw sdbus::Error(
          sdbus::Error::Name{"org.freedesktop.portal.Error.NotFound"},
          "No entry for " + table);
    }
    if (dialog) {
      const auto it = stored.find(table + " " + id + " " + app);
      const std::vector<std::string> has =
          it == stored.end() ? std::vector<std::string>{} : it->second;
      std::printf("STUB: get %s %s %s -> %s\n", table.c_str(), id.c_str(),
                  app.c_str(), has.empty() ? "unset" : has[0].c_str());
      std::fflush(stdout);
      return has;
    }
    const bool yes = id != "sms-send" && ::access(grant.c_str(), F_OK) == 0;
    std::printf("STUB: get %s %s %s -> %s\n", table.c_str(), id.c_str(),
                app.c_str(), yes ? "yes" : "unset");
    std::fflush(stdout);
    return yes ? std::vector<std::string>{"yes"} : std::vector<std::string>{};
  };

  object
      ->addVTable(
          sdbus::registerMethod("GetPermission").implementedAs(get),
          sdbus::registerMethod("SetPermission").implementedAs(set),
          sdbus::registerMethod("DeletePermission").implementedAs(remove),
          sdbus::registerSignal("Changed")
              .withParameters<
                  std::string, std::string, bool, sdbus::Variant,
                  std::map<std::string, std::vector<std::string>>>())
      .forInterface(sdbus::InterfaceName{kIface});
  changed = [&stored, &object](const std::string& table,
                               const std::string& id) {
    const std::string prefix = table + " " + id + " ";
    std::map<std::string, std::vector<std::string>> apps;
    for (const auto& [key, permissions] : stored)
      if (key.compare(0, prefix.size(), prefix) == 0)
        apps[key.substr(prefix.size())] = permissions;
    object->emitSignal("Changed")
        .onInterface(sdbus::InterfaceName{kIface})
        .withArguments(table, id, false, sdbus::Variant{std::uint8_t{0}}, apps);
  };
  auto desktop = sdbus::createObject(
      *conn, sdbus::ObjectPath{"/org/freedesktop/portal/desktop"});
  if (dialog) {
    desktop
        ->addVTable(sdbus::registerMethod("AccessDialog").implementedAs(access))
        .forInterface(
            sdbus::InterfaceName{"org.freedesktop.impl.portal.Access"});
    conn->requestName(sdbus::ServiceName{"a4l.test.Dialog"});
  }

  std::printf("STUB: ready\n");
  std::fflush(stdout);
  conn->enterEventLoop();
  return 0;
}
