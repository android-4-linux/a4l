// SPDX-License-Identifier: Apache-2.0
// Provenance: Android NotificationManager mapped to the freedesktop Desktop
// Notifications spec (org.freedesktop.Notifications); sdbus-cpp usage pattern
// after jwinarske/sdbus-cpp-examples (Apache-2.0). No GPL-3.0 sources.
#include "svc/notify/notify_backend.h"

#include "acl_config.h"
#include "log/log.h"

#include <atomic>
#include <cstddef>
#include <mutex>
#include <string_view>

#if ACL_HAVE_SDBUS
#include <sdbus-c++/sdbus-c++.h>
#include <map>
#include <vector>
#endif

namespace acl::notify {
namespace {

constexpr std::string_view kTag = "svc.notify";

// No session bus → notifications are accepted and dropped.
class NullBackend final : public INotifyBackend {
 public:
  const char* name() const noexcept override { return "null"; }
  bool available() const noexcept override { return false; }
  uint32_t notify(const NotifyContent&) override { return 0; }
  void close(uint32_t) override {}
  void set_sink(std::function<void(const NotifyEvent&)>) override {}
};

#if ACL_HAVE_SDBUS
constexpr const char* kService = "org.freedesktop.Notifications";
constexpr const char* kPath = "/org/freedesktop/Notifications";
constexpr const char* kIface = "org.freedesktop.Notifications";

// The image is sent only when its size and its byte count agree and neither
// edge is past the bound.
bool image_ok(const NotifyContent& c) {
  if (c.image_w <= 0 || c.image_h <= 0 || c.image_w > kMaxImageEdge ||
      c.image_h > kMaxImageEdge)
    return false;
  return c.image.size() == static_cast<std::size_t>(c.image_w) *
                               static_cast<std::size_t>(c.image_h) * 4;
}

bool name_has_owner(sdbus::IConnection& conn, const char* bus_name) {
  try {
    auto dbus =
        sdbus::createProxy(conn, sdbus::ServiceName{"org.freedesktop.DBus"},
                           sdbus::ObjectPath{"/org/freedesktop/DBus"});
    bool owned = false;
    dbus->callMethod("NameHasOwner")
        .onInterface(sdbus::InterfaceName{"org.freedesktop.DBus"})
        .withArguments(std::string{bus_name})
        .storeResultsTo(owned);
    return owned;
  } catch (const sdbus::Error&) {
    return false;
  }
}

class FreedesktopBackend final : public INotifyBackend {
 public:
  explicit FreedesktopBackend(std::unique_ptr<sdbus::IConnection> conn)
      : conn_(std::move(conn)) {
    proxy_ = sdbus::createProxy(*conn_, sdbus::ServiceName{kService},
                                sdbus::ObjectPath{kPath});
    proxy_->uponSignal("ActionInvoked")
        .onInterface(sdbus::InterfaceName{kIface})
        .call([this](const uint32_t id, const std::string& action_key) {
          emit({NotifyEvent::Kind::kActionInvoked, id, action_key, 0});
        });
    proxy_->uponSignal("NotificationClosed")
        .onInterface(sdbus::InterfaceName{kIface})
        .call([this](const uint32_t id, const uint32_t reason) {
          emit({NotifyEvent::Kind::kClosed, id, std::string{}, reason});
        });
    // The daemon's name alone, so that no other program's coming and going
    // wakes this one. Asked whether it is there only after that: it cannot
    // come unheard in between.
    owner_ = conn_->addMatch(
        "type='signal',sender='org.freedesktop.DBus',"
        "interface='org.freedesktop.DBus',member='NameOwnerChanged',"
        "arg0='org.freedesktop.Notifications'",
        [this](sdbus::Message msg) { on_owner(msg); }, sdbus::return_slot);
    available_ = name_has_owner(*conn_, kService);
    if (available_)
      log::i(kTag,
             "notification backend: freedesktop "
             "(org.freedesktop.Notifications)");
    else
      log::i(kTag,
             "no org.freedesktop.Notifications on the session bus yet; "
             "notifications wait for it or are dropped");
    conn_->enterEventLoopAsync();
  }

  // The loop first: its thread calls into the members below.
  ~FreedesktopBackend() override { conn_->leaveEventLoop(); }

  const char* name() const noexcept override { return "freedesktop"; }

  bool available() const noexcept override { return available_; }

  uint32_t notify(const NotifyContent& c) override {
    // Not a call the bus would start a daemon for, or have wait for one.
    if (!available_)
      return 0;
    // The spec's action list is flat: key, label, key, label.
    std::vector<std::string> actions;
    actions.reserve(c.actions.size() * 2);
    for (const auto& [key, label] : c.actions) {
      actions.push_back(key);
      actions.push_back(label);
    }
    std::map<std::string, sdbus::Variant> hints;
    if (image_ok(c)) {
      // image-data (iiibiiay): width, height, rowstride, has alpha, bits per
      // sample, channels, pixels.
      hints.emplace(
          "image-data",
          sdbus::Variant{sdbus::Struct<int32_t, int32_t, int32_t, bool, int32_t,
                                       int32_t, std::vector<uint8_t>>{
              c.image_w, c.image_h, c.image_w * 4, true, 8, 4, c.image}});
    }
    if (c.resident)
      hints.emplace("resident", sdbus::Variant{true});
    if (c.quiet)
      hints.emplace("urgency", sdbus::Variant{uint8_t{0}});
    if (!c.desktop_entry.empty())
      hints.emplace("desktop-entry", sdbus::Variant{c.desktop_entry});
    if (c.show_app)
      hints.emplace("x-kde-display-appname", sdbus::Variant{c.app});
    uint32_t id = 0;
    try {
      proxy_->callMethod("Notify")
          .onInterface(sdbus::InterfaceName{kIface})
          .withArguments(c.app, c.replaces_id, std::string{} /*icon*/,
                         c.summary, c.body, actions, hints,
                         int32_t{c.persistent ? 0 : -1} /*never, or default*/)
          .storeResultsTo(id);
    } catch (const sdbus::Error& e) {
      log::w(kTag, "Notify failed: {}", e.getMessage());
    }
    log::i(kTag, "notify id={} replaces={} app={} actions={} image={}x{}{}", id,
           c.replaces_id, c.app, c.actions.size(), image_ok(c) ? c.image_w : 0,
           image_ok(c) ? c.image_h : 0, c.quiet ? " quiet" : "");
    return id;
  }

  void close(uint32_t id) override {
    if (!available_)
      return;
    try {
      proxy_->callMethod("CloseNotification")
          .onInterface(sdbus::InterfaceName{kIface})
          .withArguments(id);
    } catch (const sdbus::Error& e) {
      log::w(kTag, "CloseNotification failed: {}", e.getMessage());
    }
  }

  void set_sink(std::function<void(const NotifyEvent&)> on_event) override {
    std::lock_guard<std::mutex> lk(m_);
    sink_ = std::move(on_event);
  }

 private:
  void on_owner(sdbus::Message& msg) {
    std::string name;
    std::string from;
    std::string to;
    try {
      msg >> name >> from >> to;
    } catch (const sdbus::Error&) {
      return;
    }
    if (name != kService)
      return;
    if (!from.empty()) {
      available_ = false;
      emit({NotifyEvent::Kind::kGone, 0, std::string{}, 0});
    }
    available_ = !to.empty();
    log::i(kTag, "the notification daemon {}", to.empty() ? "left" : "came");
    if (!to.empty())
      emit({NotifyEvent::Kind::kAvailable, 0, std::string{}, 0});
  }

  void emit(const NotifyEvent& ev) {
    std::function<void(const NotifyEvent&)> cb;
    {
      std::lock_guard<std::mutex> lk(m_);
      cb = sink_;
    }
    if (cb)
      cb(ev);
  }

  std::unique_ptr<sdbus::IConnection> conn_;
  std::unique_ptr<sdbus::IProxy> proxy_;
  sdbus::Slot owner_;
  std::atomic<bool> available_{false};
  std::mutex m_;
  std::function<void(const NotifyEvent&)> sink_;
};
#endif  // ACL_HAVE_SDBUS

}  // namespace

std::unique_ptr<INotifyBackend> make_notify_backend() {
#if ACL_HAVE_SDBUS
  // Desktop notifications live on the SESSION bus (unlike svc/net's system
  // bus).
  std::unique_ptr<sdbus::IConnection> conn;
  try {
    conn = sdbus::createSessionBusConnection();
  } catch (const sdbus::Error& e) {
    log::w(kTag, "no session bus ({}); notifications dropped", e.getMessage());
    return std::make_unique<NullBackend>();
  }
  try {
    return std::make_unique<FreedesktopBackend>(std::move(conn));
  } catch (const sdbus::Error& e) {
    log::w(kTag, "session bus refused ({}); notifications dropped",
           e.getMessage());
  }
#endif
  return std::make_unique<NullBackend>();
}

}  // namespace acl::notify
