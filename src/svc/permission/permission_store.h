// SPDX-License-Identifier: Apache-2.0
// Provenance: the XDG permission store D-Bus interface
// (org.freedesktop.impl.portal.PermissionStore, xdg-desktop-portal
// documentation) and its "devices" table as the Device portal uses it; Android
// runtime permissions (AOSP android.jar stubs, Apache-2.0). No GPL-3.0 sources.
#pragma once

#include <chrono>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace acl::permission {

// What the store holds for one app and one device.
enum class Access {
  kUnset,  // the store has no entry for the app
  kYes,
  kNo,
  kAsk,
  kUnavailable,  // no store on the bus, or the call failed
};

// "unset", "yes", "no", "ask" or "unavailable".
const char* name(Access access) noexcept;

// The store's answer for an app is a list of strings; for the devices table it
// is one of "yes", "no" and "ask". An empty list is kUnset, anything else kNo.
Access decode(const std::vector<std::string>& permissions) noexcept;

// Location has a table of its own, where an app's entry is an accuracy, "NONE"
// to "EXACT", and the time of the last use. Here it is four devices, each with
// the least accuracy it needs: "location" (any), "location-city",
// "location-area" (a neighborhood) and "location-exact".
bool is_location(std::string_view device) noexcept;

// The table and the ID of a device's entry: "location"/"location" for each of
// location's, "notifications"/"notification" for "notification" (as the
// notification portal keeps it), and "devices"/<device> for the others.
std::pair<std::string, std::string> store_key(std::string_view device);

// Whether only a "no" in the store denies the device: notifications, which the
// desktop shows unless the user has turned them off, and asks nobody about.
bool denied_only_on_no(std::string_view device) noexcept;

// What an entry of the location table says about one of those. An entry that
// is not two strings is kUnset and an unknown accuracy kNo, as the location
// portal takes them.
Access decode_location(std::string_view device,
                       const std::vector<std::string>& permissions) noexcept;

// True when `device` is an item of the comma-separated `list`, the form of
// ACL_ALLOW_DEVICES. Items are compared whole; spaces around one are ignored.
bool listed(std::string_view list, std::string_view device) noexcept;

// One GetPermission call on the session bus, for the devices table or for
// location's. Waits at most two seconds. kUnavailable without sdbus-c++.
Access query_store(const std::string& device, const std::string& app) noexcept;

// The apps that have a "yes" for `device` in the store, sorted: one Lookup
// call on the session bus, which waits at most two seconds. Not for
// location's devices. Empty without a store.
std::vector<std::string> apps_allowed(const std::string& device) noexcept;

// Whether any app has, or ACL_ALLOW_DEVICES lists the device.
bool any_app_allowed(const std::string& device) noexcept;

// Whether an app may use a device, with the store's answers kept for a short
// time: a second for an answer, thirty for a store that did not answer. Only
// kYes allows, and kAsk once the user has said so in this process (ask() in
// access_dialog.h). Thread-safe.
class DeviceAccess {
 public:
  using Clock = std::chrono::steady_clock;
  using Query =
      std::function<Access(const std::string& device, const std::string& app)>;
  using Now = std::function<Clock::time_point()>;

  // `allow` is the ACL_ALLOW_DEVICES value: devices allowed whatever the store
  // says. "location" there is every accuracy.
  DeviceAccess(std::string allow, Query query, Now now = &Clock::now);

  bool allowed(const std::string& device, const std::string& app);

  // The user was just asked: the kept answer goes, and `allow` holds for as
  // long as the store says kAsk.
  void answered(const std::string& device, const std::string& app, bool allow);

  // The store's entries for this app changed outside this process: its kept
  // answers go.
  void changed(const std::string& app);

 private:
  struct Entry {
    Access access;
    Clock::time_point until;
  };

  std::string allow_;
  Query query_;
  Now now_;
  std::mutex mutex_;
  std::map<std::pair<std::string, std::string>, Entry> cache_;
  std::set<std::pair<std::string, std::string>> said_yes_;
};

// A store entry's permissions: app to what it may.
using StoreEntry = std::map<std::string, std::vector<std::string>>;

// The apps whose permissions differ between two versions of a store entry,
// in order.
std::vector<std::string> changed_apps(const StoreEntry& before,
                                      const StoreEntry& after);

// Has `changed(app)` called for each app whose answer in the store changes
// from now on, whoever changed it (the store's Changed signal), after this
// process's kept answers for the app are dropped. On a thread of its own. The
// first change to an entry names every app in it: what it held before is not
// known. Once a process: a later call changes nothing and returns what the
// first did. False without a store.
bool watch_store(std::function<void(const std::string& app)> changed);

// The process's DeviceAccess: ACL_ALLOW_DEVICES and query_store.
bool device_allowed(const std::string& device, const std::string& app);

// The same, with the user asked where the store has no answer. `label` is the
// app's name for the dialog. Waits for the user: not for a main thread.
bool device_request(const std::string& device,
                    const std::string& app,
                    const std::string& label,
                    bool refused_only = false);

// Whether the user has refused it once and can be asked once more
// (shouldShowRequestPermissionRationale). Kept for a second, as an app may look
// each time it draws.
bool device_refused_once(const std::string& device, const std::string& app);

}  // namespace acl::permission
