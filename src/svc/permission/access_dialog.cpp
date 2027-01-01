// SPDX-License-Identifier: Apache-2.0
// Provenance: the portal backends' D-Bus interfaces
// org.freedesktop.impl.portal.Access and .Request,
// org.freedesktop.impl.portal.PermissionStore.SetPermission, the .portal files
// and portals.conf(5) (xdg-desktop-portal documentation); sdbus-c++ usage after
// permission_store.cpp. No GPL-3.0 sources.
#include "svc/permission/access_dialog.h"

#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <utility>

#include "acl_config.h"
#include "log/log.h"
#include "wm/shown_window.h"

#if ACL_HAVE_SDBUS
#include <sdbus-c++/sdbus-c++.h>
#endif

namespace acl::permission {
namespace {

constexpr std::string_view kTag = "svc.permission";
constexpr const char* kAccess = "org.freedesktop.impl.portal.Access";
constexpr std::size_t kMaxName = 64;

std::vector<std::string> split(std::string_view s, char by) {
  std::vector<std::string> out;
  while (!s.empty()) {
    const auto end = s.find(by);
    if (end != 0)
      out.emplace_back(s.substr(0, end));
    if (end == std::string_view::npos)
      break;
    s.remove_prefix(end + 1);
  }
  return out;
}

std::string lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](char c) {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c;
  });
  return s;
}

// One group of a key file.
std::map<std::string, std::string> read_group(const std::string& path,
                                              std::string_view group) {
  std::map<std::string, std::string> out;
  std::ifstream in(path);
  bool in_group = false;
  for (std::string line; std::getline(in, line);) {
    while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
      line.pop_back();
    if (line.empty() || line[0] == '#')
      continue;
    if (line[0] == '[') {
      in_group = line == "[" + std::string(group) + "]";
      continue;
    }
    const auto eq = line.find('=');
    if (!in_group || eq == std::string::npos)
      continue;
    std::string key = line.substr(0, eq);
    while (!key.empty() && key.back() == ' ')
      key.pop_back();
    const auto value = line.find_first_not_of(' ', eq + 1);
    out.emplace(std::move(key),
                value == std::string::npos ? "" : line.substr(value));
  }
  return out;
}

struct Backend {
  std::string id;  // the file's name without ".portal"
  std::string bus_name;
  std::vector<std::string> use_in;
};

// Those that have the access dialog, by name.
std::vector<Backend> access_backends(const std::vector<std::string>& dirs) {
  std::map<std::string, Backend> found;
  for (const std::string& dir : dirs) {
    std::error_code ec;
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end;
         it.increment(ec)) {
      if (it->path().extension() != ".portal")
        continue;
      const std::string id = it->path().stem().string();
      const auto g = read_group(it->path().string(), "portal");
      const auto bus = g.find("DBusName");
      const auto interfaces = g.find("Interfaces");
      if (bus == g.end() || interfaces == g.end())
        continue;
      const auto list = split(interfaces->second, ';');
      if (std::find(list.begin(), list.end(), kAccess) == list.end())
        continue;
      const auto use = g.find("UseIn");
      found.try_emplace(
          id, Backend{id, bus->second,
                      use == g.end() ? std::vector<std::string>{}
                                     : split(lower(use->second), ';')});
    }
  }
  std::vector<Backend> out;
  for (auto& [id, backend] : found)
    out.push_back(std::move(backend));
  return out;
}

void add_dirs(std::vector<std::string>* to,
              const char* variable,
              std::string_view fallback,
              std::string_view below) {
  const char* v = std::getenv(variable);
  for (const std::string& d :
       split(v != nullptr && v[0] != '\0' ? v : fallback, ':'))
    if (d[0] == '/')
      to->push_back(d + std::string(below));
}

}  // namespace

PortalDirs portal_dirs() {
  PortalDirs dirs;
  const char* home = std::getenv("HOME");
  const std::string h = home != nullptr ? home : "";
  add_dirs(&dirs.config, "XDG_CONFIG_HOME", h + "/.config",
           "/xdg-desktop-portal");
  add_dirs(&dirs.config, "XDG_CONFIG_DIRS", "/etc/xdg", "/xdg-desktop-portal");
  dirs.config.emplace_back("/etc/xdg-desktop-portal");
  // Not XDG_DATA_HOME: a run can have one of its own (--data-dir).
  add_dirs(&dirs.config, "XDG_DATA_DIRS", "/usr/local/share:/usr/share",
           "/xdg-desktop-portal");
  dirs.config.emplace_back("/usr/share/xdg-desktop-portal");
  add_dirs(&dirs.portals, "XDG_DATA_DIRS", "/usr/local/share:/usr/share",
           "/xdg-desktop-portal/portals");
  dirs.portals.emplace_back("/usr/share/xdg-desktop-portal/portals");
  return dirs;
}

std::string access_backend(const PortalDirs& dirs, std::string_view desktops) {
  const std::vector<Backend> backends = access_backends(dirs.portals);
  if (backends.empty())
    return {};
  const std::vector<std::string> names =
      split(lower(std::string(desktops)), ':');
  // The first file there is decides, whatever it says.
  for (const std::string& dir : dirs.config) {
    std::vector<std::string> files;
    for (const std::string& n : names)
      files.push_back(dir + "/" + n + "-portals.conf");
    files.push_back(dir + "/portals.conf");
    for (const std::string& file : files) {
      std::error_code ec;
      if (!std::filesystem::is_regular_file(file, ec))
        continue;
      const auto g = read_group(file, "preferred");
      auto it = g.find(kAccess);
      if (it == g.end())
        it = g.find("default");
      if (it == g.end())
        return {};
      for (const std::string& want : split(it->second, ';')) {
        if (want == "none")
          return {};
        for (const Backend& b : backends)
          if (want == "*" || want == b.id)
            return b.bus_name;
      }
      return {};
    }
  }
  for (const std::string& n : names)
    for (const Backend& b : backends)
      if (std::find(b.use_in.begin(), b.use_in.end(), n) != b.use_in.end())
        return b.bus_name;
  return {};
}

std::string dialog_name(std::string_view label, const std::string& app) {
  std::string out;
  for (const char c : label)
    if (static_cast<unsigned char>(c) >= 0x20 && c != 0x7f && c != '<' &&
        c != '>')
      out.push_back(c);
  if (out.size() > kMaxName) {
    std::size_t end = kMaxName;
    while (end > 0 && (static_cast<unsigned char>(out[end]) & 0xc0) == 0x80)
      --end;  // not inside a character
    out.resize(end);
  }
  return out.find_first_not_of(' ') == std::string::npos ? app : out;
}

namespace {

struct Question {
  const char* device;
  const char* use;  // "Allow <app> to ...?"
  const char* body;
  const char* icon;
};
constexpr Question kQuestions[] = {
    {"microphone", "use the microphone", "", "audio-input-microphone-symbolic"},
    {"camera", "use the camera", "", "camera-web-symbolic"},
    {"location-exact", "use your location", "", "find-location-symbolic"},
    {"location", "use your approximate location",
     "It is told the area you are in, about 2 km wide.",
     "find-location-symbolic"},
    {"sms-read", "read your text messages",
     "This includes messages with sign-in codes.", "mail-unread-symbolic"},
    {"sms-send", "send text messages",
     "Messages can cost money and reach other people.", "mail-send-symbolic"},
    {"sms-app", "be your text message app",
     "It reads and sends your text messages, and sees the phone's status, "
     "its number and the SIM card's serial number.",
     "mail-unread-symbolic"},
    {"calls-read", "see who calls you", "", "call-start-symbolic"},
    {"calls-make", "make phone calls",
     "Calls can cost money and reach other people.", "call-start-symbolic"},
    {"nearby", "find and connect to nearby devices",
     "This includes the Bluetooth devices it is paired with.",
     "bluetooth-active-symbolic"},
    {"bluetooth-on", "turn on Bluetooth",
     "It is off now. It goes on for the whole device.",
     "bluetooth-active-symbolic"},
    {"phone-state", "see the phone's status and number",
     "This includes whether a call is under way.", "phone-symbolic"},
    {"install-apps", "install and remove apps",
     "An app it installs runs with your access to this computer.",
     "system-software-install-symbolic"},
    {"accounts", "see your accounts",
     "It is told their names, such as your Google account's email address, and "
     "can ask to sign in with them.",
     "avatar-default-symbolic"},
    {"notification", "show notifications", "",
     "preferences-desktop-notification-symbolic"},
};

}  // namespace

#if ACL_HAVE_SDBUS

Answer show_dialog(const std::string& device,
                   const std::string& app,
                   const std::string& label) noexcept {
  constexpr std::chrono::minutes kPatience{5};
  static std::atomic<std::uint32_t> next{1};
  try {
    const auto* q = std::find_if(
        std::begin(kQuestions), std::end(kQuestions),
        [&device](const Question& x) { return device == x.device; });
    if (q == std::end(kQuestions))
      return Answer::kNone;
    const char* desktops = std::getenv("XDG_CURRENT_DESKTOP");
    const std::string backend =
        access_backend(portal_dirs(), desktops != nullptr ? desktops : "");
    if (backend.empty()) {
      log::i(kTag, "no desktop dialog to ask about the {} with", device);
      return Answer::kNone;
    }
    // Over the app's window: a dialog from before it would be behind it.
    wm::shown_window().await(std::chrono::seconds(30));
    const wm::ShownWindow::Asking asking{wm::shown_window()};
    auto conn = sdbus::createSessionBusConnection();
    const sdbus::ServiceName service{backend};
    const sdbus::ObjectPath handle{
        "/org/freedesktop/portal/desktop/request/a4l/p" +
        std::to_string(::getpid()) + "_" + std::to_string(next.fetch_add(1))};
    auto desktop = sdbus::createProxy(
        *conn, service, sdbus::ObjectPath{"/org/freedesktop/portal/desktop"});
    const std::map<std::string, sdbus::Variant> options{
        {"deny_label", sdbus::Variant{std::string{"Don't Allow"}}},
        {"grant_label", sdbus::Variant{std::string{"Allow"}}},
        {"icon", sdbus::Variant{std::string{q->icon}}},
        {"modal", sdbus::Variant{true}},
    };
    const std::string title =
        "Allow " + dialog_name(label, app) + " to " + q->use + "?";
    std::uint32_t response = 2;
    std::map<std::string, sdbus::Variant> results;
    try {
      desktop->callMethod("AccessDialog")
          .onInterface(sdbus::InterfaceName{kAccess})
          .withTimeout(kPatience)
          .withArguments(handle, app, wm::shown_window().parent(), title,
                         "Android app: " + app, std::string{q->body}, options)
          .storeResultsTo(response, results);
    } catch (const sdbus::Error& e) {
      log::i(kTag, "no answer about the {} ({})", device,
             std::string{e.getName()});
      // Nobody waits for the dialog any more.
      sdbus::createProxy(*conn, service, handle)
          ->callMethod("Close")
          .onInterface(
              sdbus::InterfaceName{"org.freedesktop.impl.portal.Request"})
          .withTimeout(std::chrono::seconds(2));
      return Answer::kNone;
    }
    return response == 0   ? Answer::kGranted
           : response == 1 ? Answer::kDenied
                           : Answer::kNone;
  } catch (...) {
    return Answer::kNone;
  }
}

bool store_answer(const std::string& device,
                  const std::string& app,
                  bool allow) noexcept {
  try {
    const bool location = is_location(device);
    const auto [table, id] = store_key(device);
    std::vector<std::string> permissions{allow ? "yes" : "no"};
    if (location) {
      // As the location portal stores it: the accuracy, and when it was last
      // used in microseconds of the monotonic clock, 0 for never.
      permissions = {!allow                       ? "NONE"
                     : device == "location-exact" ? "EXACT"
                                                  : "NEIGHBORHOOD",
                     "0"};
    }
    auto conn = sdbus::createSessionBusConnection();
    sdbus::createProxy(
        *conn,
        sdbus::ServiceName{"org.freedesktop.impl.portal.PermissionStore"},
        sdbus::ObjectPath{"/org/freedesktop/impl/portal/PermissionStore"})
        ->callMethod("SetPermission")
        .onInterface(
            sdbus::InterfaceName{"org.freedesktop.impl.portal.PermissionStore"})
        .withTimeout(std::chrono::seconds(2))
        .withArguments(table, true, id, app, permissions);
    return true;
  } catch (const sdbus::Error& e) {
    log::w(kTag, "the answer about the {} was not stored ({})", device,
           std::string{e.getName()});
  } catch (...) {
  }
  return false;
}

namespace {
constexpr const char* kRefused = "a4l-refused";  // the table
constexpr const char* kStore =
    "org.freedesktop.impl.portal.PermissionStore";  // bus name and interface

std::unique_ptr<sdbus::IProxy> store_proxy(sdbus::IConnection& conn) {
  return sdbus::createProxy(
      conn, sdbus::ServiceName{kStore},
      sdbus::ObjectPath{"/org/freedesktop/impl/portal/PermissionStore"});
}
// One entry for every accuracy of location, as in the store's own table.
std::string refused_id(const std::string& device) {
  return is_location(device) ? "location" : device;
}
}  // namespace

bool refused_once(const std::string& device, const std::string& app) noexcept {
  try {
    auto conn = sdbus::createSessionBusConnection();
    std::vector<std::string> entry;
    store_proxy(*conn)
        ->callMethod("GetPermission")
        .onInterface(sdbus::InterfaceName{kStore})
        .withTimeout(std::chrono::seconds(2))
        .withArguments(std::string{kRefused}, refused_id(device), app)
        .storeResultsTo(entry);
    return !entry.empty();
  } catch (...) {
    return false;  // NotFound: nothing was ever refused
  }
}

void set_refused_once(const std::string& device,
                      const std::string& app,
                      bool refused) noexcept {
  try {
    auto conn = sdbus::createSessionBusConnection();
    auto store = store_proxy(*conn);
    if (refused) {
      store->callMethod("SetPermission")
          .onInterface(sdbus::InterfaceName{kStore})
          .withTimeout(std::chrono::seconds(2))
          .withArguments(std::string{kRefused}, true, refused_id(device), app,
                         std::vector<std::string>{"once"});
    } else {
      store->callMethod("DeletePermission")
          .onInterface(sdbus::InterfaceName{kStore})
          .withTimeout(std::chrono::seconds(2))
          .withArguments(std::string{kRefused}, refused_id(device), app);
    }
  } catch (const sdbus::Error& e) {
    log::w(kTag, "the first no about the {} was not {} ({})", device,
           refused ? "stored" : "cleared", std::string{e.getName()});
  } catch (...) {
  }
}

void forget_answers(const std::string& app) noexcept {
  if (app.empty())
    return;
  try {
    std::set<std::pair<std::string, std::string>> entries;
    for (const Question& q : kQuestions) {
      entries.insert(store_key(q.device));
      entries.insert({kRefused, refused_id(q.device)});
    }
    auto conn = sdbus::createSessionBusConnection();
    auto store = store_proxy(*conn);
    for (const auto& [table, id] : entries) {
      try {
        store->callMethod("DeletePermission")
            .onInterface(sdbus::InterfaceName{kStore})
            .withTimeout(std::chrono::seconds(2))
            .withArguments(table, id, app);
      } catch (const sdbus::Error& e) {
        // Nothing was ever asked of this kind.
        if (e.getName() == "org.freedesktop.portal.Error.NotFound")
          continue;
        log::w(kTag, "the answers about {} were not all cleared ({})", app,
               std::string{e.getName()});
        return;  // no store, or one that does not answer
      }
    }
  } catch (...) {
  }
}

#else

void forget_answers(const std::string&) noexcept {}
bool refused_once(const std::string&, const std::string&) noexcept {
  return false;
}
void set_refused_once(const std::string&, const std::string&, bool) noexcept {}

Answer show_dialog(const std::string&,
                   const std::string&,
                   const std::string&) noexcept {
  return Answer::kNone;
}
bool store_answer(const std::string&, const std::string&, bool) noexcept {
  return false;
}

#endif

bool ask(const Asker& asker,
         const std::string& device,
         const std::string& app,
         const std::string& label,
         bool refused_only) {
  if (device.empty() || app.empty())
    return false;
  // One at a time, in the order they came: a mutex does not keep it.
  static std::mutex mu;
  static std::condition_variable turn;
  static std::uint64_t last = 0;
  static std::uint64_t serving = 0;
  struct Turn {
    Turn() {
      std::unique_lock<std::mutex> lock(mu);
      const std::uint64_t mine = last++;
      turn.wait(lock, [mine] { return serving == mine; });
    }
    ~Turn() {
      {
        const std::lock_guard<std::mutex> lock(mu);
        ++serving;
      }
      turn.notify_all();
    }
    Turn(const Turn&) = delete;
    Turn& operator=(const Turn&) = delete;
  };
  const Turn one;
  // Read again: an earlier question may have been the same one.
  const Access before = asker.query(device, app);
  const bool final_no = before == Access::kNo;
  if (before != Access::kUnset && before != Access::kAsk &&
      !(refused_only && final_no))
    return before == Access::kYes;
  const bool once = before == Access::kUnset && asker.refused(device, app);
  if (refused_only && !final_no && !once)
    return false;
  const Answer answer = asker.dialog(device, app, label);
  if (answer == Answer::kNone)
    return false;
  const bool allow = answer == Answer::kGranted;
  log::i(kTag, "the user {} {} the {}", allow ? "allows" : "denies", app,
         device);
  if (before == Access::kAsk)
    return allow;
  // Accounts: a4l asks when the app looks for them, not the app itself, so
  // that a second question would come with its next look.
  if (allow || once || (device == "accounts" && !final_no))
    asker.store(device, app, allow);
  else if (!final_no)
    asker.set_refused(device, app, true);
  if (once)
    asker.set_refused(device, app, false);
  return allow;
}

}  // namespace acl::permission
