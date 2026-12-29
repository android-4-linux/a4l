// SPDX-License-Identifier: Apache-2.0
// Provenance: Android android.app.NotificationManager behavior (AOSP
// android.jar docs, Apache-2.0) mapped to the freedesktop Desktop Notifications
// spec (org.freedesktop.Notifications: Notify/CloseNotification +
// ActionInvoked/ NotificationClosed); sdbus-cpp usage pattern after
// jwinarske/sdbus-cpp-examples (Apache-2.0). No GPL-3.0 sources.
//
// svc/notify posts an app's notifications to the host notification daemon
// (GNOME Shell, etc.) over the session bus, and delivers the user's
// action/dismissal back.
#ifndef ACL_SVC_NOTIFY_NOTIFY_BACKEND_H
#define ACL_SVC_NOTIFY_NOTIFY_BACKEND_H

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace acl::notify {

// The largest image edge a backend sends. A large icon can be a full-size
// album cover, and the daemon takes the pixels in the Notify message.
inline constexpr int kMaxImageEdge = 512;

// One notification as the host daemon takes it.
struct NotifyContent {
  std::string app;           // the posting app's label
  uint32_t replaces_id = 0;  // the server id to replace, 0 for a new one
  std::string summary;       // title
  std::string body;          // text
  // (key, label) pairs. The key comes back in ActionInvoked; "default" is the
  // click on the notification itself.
  std::vector<std::pair<std::string, std::string>> actions;
  // RGBA, 8 bits per channel, not premultiplied, image_w * 4 bytes per row.
  // Empty for no image.
  std::vector<uint8_t> image;
  int image_w = 0;
  int image_h = 0;
  // Stays up after an action is invoked (transport controls).
  bool resident = false;
  // Never expires: it stays, and its actions with it, until the user closes
  // it. A shell that hides a notification after a time otherwise closes it
  // then (Plasma), and a click on what its history shows is not sent.
  bool persistent = false;
  // To be listed, not shown over what the user is doing: urgency "low".
  bool quiet = false;
  // The desktop entry the notification is for, without ".desktop"; the shell
  // shows that app's name and icon. Empty for none.
  std::string desktop_entry;
  // Show `app` over the notification, not the desktop entry's name. Plasma's
  // hint; others ignore it.
  bool show_app = false;
};

// A host-side notification event routed back to the app layer.
struct NotifyEvent {
  // kGone: the notification daemon left, and with it what it showed and the
  // ids it gave. kAvailable: one came.
  enum class Kind { kActionInvoked, kClosed, kGone, kAvailable };
  Kind kind;
  uint32_t id = 0;         // the server id returned by notify()
  std::string action_key;  // kActionInvoked (e.g. "default")
  uint32_t reason =
      0;  // kClosed: 1 expired, 2 dismissed, 3 CloseNotification, 4 undefined
};

class INotifyBackend {
 public:
  virtual ~INotifyBackend() = default;
  virtual const char* name() const noexcept = 0;

  // Whether there is a daemon to post to now. True before kAvailable is
  // delivered.
  virtual bool available() const noexcept = 0;
  // Post a notification, or replace content.replaces_id; returns the server
  // id (0 on failure, and while there is no daemon).
  virtual uint32_t notify(const NotifyContent& content) = 0;
  // Dismiss a previously posted notification by server id.
  virtual void close(uint32_t id) = 0;
  // Register the sink for events, which come on the backend's own thread. At
  // most one; replaces.
  virtual void set_sink(std::function<void(const NotifyEvent&)> on_event) = 0;
};

// The backend for org.freedesktop.Notifications on the session bus. The daemon
// need not be there yet: a program started with the session runs before the
// shell has one. With no session bus (or no sdbus-c++) a Null backend
// (notifications dropped). Never returns null.
std::unique_ptr<INotifyBackend> make_notify_backend();

}  // namespace acl::notify

#endif  // ACL_SVC_NOTIFY_NOTIFY_BACKEND_H
