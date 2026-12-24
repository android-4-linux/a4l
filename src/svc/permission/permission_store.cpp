// SPDX-License-Identifier: Apache-2.0
// Provenance: the XDG permission store D-Bus interface
// (org.freedesktop.impl.portal.PermissionStore.GetPermission,
// xdg-desktop-portal documentation). sdbus-cpp usage after
// jwinarske/sdbus-cpp-examples (Apache-2.0) and svc/appearance. No GPL-3.0
// sources.
#include "svc/permission/permission_store.h"

#include "acl_config.h"
#include "log/log.h"
#include "svc/permission/access_dialog.h"

#include <algorithm>
#include <cstdlib>
#include <memory>

#if ACL_HAVE_SDBUS
#include <sdbus-c++/sdbus-c++.h>
#endif

namespace acl::permission {
namespace {

constexpr std::string_view kTag = "svc.permission";
constexpr std::chrono::seconds kAnswerLife{1};
constexpr std::chrono::seconds kUnavailableLife{30};

std::string_view trim(std::string_view s) noexcept {
  while (!s.empty() && (s.front() == ' ' || s.front() == '\t'))
    s.remove_prefix(1);
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t'))
    s.remove_suffix(1);
  return s;
}

}  // namespace

const char* name(Access a) noexcept {
  switch (a) {
    case Access::kUnset:
      return "unset";
    case Access::kYes:
      return "yes";
    case Access::kNo:
      return "no";
    case Access::kAsk:
      return "ask";
    case Access::kUnavailable:
      return "unavailable";
  }
  return "?";
}

Access decode(const std::vector<std::string>& permissions) noexcept {
  if (permissions.empty())
    return Access::kUnset;
  if (permissions.size() == 1) {
    if (permissions[0] == "yes")
      return Access::kYes;
    if (permissions[0] == "ask")
      return Access::kAsk;
  }
  return Access::kNo;
}

namespace {
// The store's accuracies, in order, and the least one each device needs.
constexpr std::string_view kAccuracies[] = {"NONE",         "COUNTRY", "CITY",
                                            "NEIGHBORHOOD", "STREET",  "EXACT"};
int least_accuracy(std::string_view device) noexcept {
  return device == "location"         ? 1
         : device == "location-city"  ? 2
         : device == "location-area"  ? 3
         : device == "location-exact" ? 5
                                      : -1;
}
}  // namespace

bool is_location(std::string_view device) noexcept {
  return least_accuracy(device) > 0;
}

std::pair<std::string, std::string> store_key(std::string_view device) {
  if (is_location(device))
    return {"location", "location"};
  if (device == "notification")
    return {"notifications", "notification"};
  return {"devices", std::string{device}};
}

bool denied_only_on_no(std::string_view device) noexcept {
  return device == "notification";
}

Access decode_location(std::string_view device,
                       const std::vector<std::string>& permissions) noexcept {
  if (permissions.size() < 2)
    return Access::kUnset;
  const int least = least_accuracy(device);
  for (int i = 0; i < static_cast<int>(std::size(kAccuracies)); ++i)
    if (kAccuracies[i] == permissions[0])
      return least > 0 && i >= least ? Access::kYes : Access::kNo;
  return Access::kNo;
}

bool listed(std::string_view list, std::string_view device) noexcept {
  if (device.empty())
    return false;
  while (!list.empty()) {
    const auto comma = list.find(',');
    if (trim(list.substr(0, comma)) == device)
      return true;
    if (comma == std::string_view::npos)
      break;
    list.remove_prefix(comma + 1);
  }
  return false;
}

#if ACL_HAVE_SDBUS

Access query_store(const std::string& device, const std::string& app) noexcept {
  try {
    auto conn = sdbus::createSessionBusConnection();
    auto store = sdbus::createProxy(
        *conn,
        sdbus::ServiceName{"org.freedesktop.impl.portal.PermissionStore"},
        sdbus::ObjectPath{"/org/freedesktop/impl/portal/PermissionStore"});
    const bool location = is_location(device);
    const auto [table, id] = store_key(device);
    std::vector<std::string> permissions;
    store->callMethod("GetPermission")
        .onInterface(
            sdbus::InterfaceName{"org.freedesktop.impl.portal.PermissionStore"})
        .withTimeout(std::chrono::seconds(2))
        .withArguments(table, id, app)
        .storeResultsTo(permissions);
    return location ? decode_location(device, permissions)
                    : decode(permissions);
  } catch (const sdbus::Error& e) {
    // The store answers NotFound for a table or a device nothing was ever set
    // in, which is an app with no entry.
    if (e.getName() == "org.freedesktop.portal.Error.NotFound")
      return Access::kUnset;
    log::i(kTag, "no permission store ({})", std::string{e.getName()});
    return Access::kUnavailable;
  } catch (...) {
    return Access::kUnavailable;
  }
}

std::vector<std::string> apps_allowed(const std::string& device) noexcept {
  std::vector<std::string> apps;
  if (is_location(device))
    return apps;
  try {
    auto conn = sdbus::createSessionBusConnection();
    auto store = sdbus::createProxy(
        *conn,
        sdbus::ServiceName{"org.freedesktop.impl.portal.PermissionStore"},
        sdbus::ObjectPath{"/org/freedesktop/impl/portal/PermissionStore"});
    const auto [table, id] = store_key(device);
    StoreEntry permissions;
    sdbus::Variant data;
    store->callMethod("Lookup")
        .onInterface(
            sdbus::InterfaceName{"org.freedesktop.impl.portal.PermissionStore"})
        .withTimeout(std::chrono::seconds(2))
        .withArguments(table, id)
        .storeResultsTo(permissions, data);
    // A map: the apps come sorted.
    for (const auto& [app, list] : permissions) {
      if (decode(list) == Access::kYes)
        apps.push_back(app);
    }
  } catch (...) {
    // No store, or no entry: nobody has it.
    apps.clear();
  }
  return apps;
}

#else

std::vector<std::string> apps_allowed(const std::string&) noexcept {
  return {};
}

Access query_store(const std::string&, const std::string&) noexcept {
  return Access::kUnavailable;
}

#endif

DeviceAccess::DeviceAccess(std::string allow, Query query, Now now)
    : allow_(std::move(allow)),
      query_(std::move(query)),
      now_(std::move(now)) {}

bool DeviceAccess::allowed(const std::string& device, const std::string& app) {
  if (device.empty() || app.empty())
    return false;
  if (listed(allow_, device) ||
      (is_location(device) && listed(allow_, "location")))
    return true;
  const std::lock_guard<std::mutex> lock(mutex_);
  const auto at = now_();
  auto key = std::make_pair(device, app);
  const auto it = cache_.find(key);
  const auto allows = [this, &key](Access access) {
    return access == Access::kYes ||
           (access == Access::kAsk && said_yes_.count(key) != 0);
  };
  if (it != cache_.end() && at < it->second.until)
    return allows(it->second.access);
  // Under the lock: a second thread asking the same question waits for this
  // answer and does not make its own call.
  Access access = query_(device, app);
  // Play services finds the position for other apps and never asks: Android
  // gives it the permission, and those of nearby devices and the phone's state.
  // Each app it serves is asked about itself, and an entry of the user's for
  // Play services counts.
  if (access == Access::kUnset &&
      (is_location(device) || device == "nearby" || device == "phone-state") &&
      app == "com.google.android.gms")
    access = Access::kYes;
  // The Play Store and Play services install without a question, as the
  // holders of Android's install permission do. A user's entry for either
  // counts. The name is the one the app runs under, which a4l takes from the
  // app (SECURITY.md).
  if (access == Access::kUnset && device == "install-apps" &&
      (app == "com.android.vending" || app == "com.google.android.gms"))
    access = Access::kYes;
  if (denied_only_on_no(device) && access != Access::kNo)
    access = Access::kYes;
  // One line for location's entry, not one for each accuracy.
  // And none for notifications that are on, as nearly every app's are.
  const bool tell = device != "location-area" && device != "location-city" &&
                    !(denied_only_on_no(device) && access == Access::kYes);
  if (tell && (it == cache_.end() || it->second.access != access)) {
    if (access == Access::kYes) {
      log::i(kTag, "{} may use the {}", app, device);
    } else if (denied_only_on_no(device)) {
      log::i(kTag,
             "{} may not show notifications (store: no); to allow it: "
             "flatpak permission-set notifications notification {} yes",
             app, app);
    } else if (is_location(device)) {
      log::i(kTag,
             "{} may not use the {} (store: {}); to allow it: flatpak "
             "permission-set location location {} EXACT 0, or "
             "ACL_ALLOW_DEVICES=location",
             app, device, name(access), app);
    } else {
      log::i(kTag,
             "{} may not use the {} (store: {}); to allow it: flatpak "
             "permission-set devices {} {} yes, or ACL_ALLOW_DEVICES={}",
             app, device, name(access), device, app, device);
    }
  }
  const auto life =
      access == Access::kUnavailable ? kUnavailableLife : kAnswerLife;
  cache_.insert_or_assign(key, Entry{access, at + life});
  return allows(access);
}

void DeviceAccess::answered(const std::string& device,
                            const std::string& app,
                            bool allow) {
  const std::lock_guard<std::mutex> lock(mutex_);
  const auto key = std::make_pair(device, app);
  // All of the app's: one entry answers for every accuracy of location.
  std::erase_if(cache_,
                [&app](const auto& e) { return e.first.second == app; });
  if (allow)
    said_yes_.insert(key);
  else
    said_yes_.erase(key);
}

void DeviceAccess::changed(const std::string& app) {
  const std::lock_guard<std::mutex> lock(mutex_);
  std::erase_if(cache_,
                [&app](const auto& e) { return e.first.second == app; });
}

std::vector<std::string> changed_apps(const StoreEntry& before,
                                      const StoreEntry& after) {
  std::vector<std::string> apps;
  for (const auto& [app, permissions] : after) {
    const auto it = before.find(app);
    if (it == before.end() || it->second != permissions)
      apps.push_back(app);
  }
  for (const auto& [app, permissions] : before)
    if (after.find(app) == after.end())
      apps.push_back(app);
  std::sort(apps.begin(), apps.end());
  return apps;
}

namespace {

DeviceAccess& process_access() {
  static DeviceAccess access = [] {
    const char* allow = std::getenv("ACL_ALLOW_DEVICES");
    return DeviceAccess(allow != nullptr ? allow : "", &query_store);
  }();
  return access;
}

// refused_once's answers, for a second.
class Refusals {
 public:
  bool get(const std::string& device, const std::string& app) {
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto now = DeviceAccess::Clock::now();
    auto& e = kept_[{device, app}];
    if (now >= e.until)
      e = {refused_once(device, app), now + std::chrono::seconds(1)};
    return e.refused;
  }
  void forget() {
    const std::lock_guard<std::mutex> lock(mutex_);
    kept_.clear();
  }

 private:
  struct Entry {
    bool refused = false;
    DeviceAccess::Clock::time_point until{};
  };
  std::mutex mutex_;
  std::map<std::pair<std::string, std::string>, Entry> kept_;
};
Refusals& refusals() {
  static Refusals r;
  return r;
}

}  // namespace

#if ACL_HAVE_SDBUS

bool watch_store(std::function<void(const std::string& app)> changed) {
  static std::mutex mutex;
  static std::unique_ptr<sdbus::IConnection> conn;
  static std::unique_ptr<sdbus::IProxy> store;
  static bool tried = false;
  static bool watching = false;
  const std::lock_guard<std::mutex> lock(mutex);
  if (tried || !changed)
    return watching;
  tried = true;
  try {
    conn = sdbus::createSessionBusConnection();
    store = sdbus::createProxy(
        *conn,
        sdbus::ServiceName{"org.freedesktop.impl.portal.PermissionStore"},
        sdbus::ObjectPath{"/org/freedesktop/impl/portal/PermissionStore"});
    // Only the event thread reads and writes the entries seen so far.
    auto seen = std::make_shared<
        std::map<std::pair<std::string, std::string>, StoreEntry>>();
    store->uponSignal("Changed")
        .onInterface(
            sdbus::InterfaceName{"org.freedesktop.impl.portal.PermissionStore"})
        .call([seen, changed = std::move(changed)](
                  const std::string& table, const std::string& id, bool deleted,
                  const sdbus::Variant&, const StoreEntry& permissions) {
          if (table != "devices" && table != "location" &&
              table != "notifications")
            return;
          StoreEntry& before = (*seen)[{table, id}];
          StoreEntry after = deleted ? StoreEntry{} : permissions;
          const std::vector<std::string> apps = changed_apps(before, after);
          before = std::move(after);
          for (const std::string& app : apps) {
            process_access().changed(app);
            changed(app);
          }
          if (!apps.empty())
            refusals().forget();
        });
    conn->enterEventLoopAsync();
    watching = true;
    log::i(kTag, "watching the permission store for changed answers");
  } catch (const sdbus::Error& e) {
    log::i(kTag, "the permission store's changes are not watched ({})",
           std::string{e.getName()});
    store.reset();
    conn.reset();
  } catch (...) {
    store.reset();
    conn.reset();
  }
  return watching;
}

#else

bool watch_store(std::function<void(const std::string&)>) {
  return false;
}

#endif

bool any_app_allowed(const std::string& device) noexcept {
  if (is_location(device))
    return false;
  const char* allow = std::getenv("ACL_ALLOW_DEVICES");
  return (allow != nullptr && listed(allow, device)) ||
         !apps_allowed(device).empty();
}

bool device_allowed(const std::string& device, const std::string& app) {
  return process_access().allowed(device, app);
}

bool device_request(const std::string& device,
                    const std::string& app,
                    const std::string& label,
                    bool refused_only) {
  DeviceAccess& access = process_access();
  if (access.allowed(device, app))
    return true;
  const bool allow = ask({&query_store, &show_dialog, &store_answer,
                          &refused_once, &set_refused_once},
                         device, app, label, refused_only);
  access.answered(device, app, allow);
  refusals().forget();
  return access.allowed(device, app);
}

bool device_refused_once(const std::string& device, const std::string& app) {
  return !device.empty() && !app.empty() &&
         !process_access().allowed(device, app) && refusals().get(device, app);
}

}  // namespace acl::permission
