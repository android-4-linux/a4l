// SPDX-License-Identifier: Apache-2.0
// Provenance: the portal backends' D-Bus interface
// org.freedesktop.impl.portal.Access, the .portal files and portals.conf(5)
// (xdg-desktop-portal documentation). No GPL-3.0 sources.
//
// The desktop's own dialog for "may this app use the microphone?". It is the
// one xdg-desktop-portal asks with, shown by the desktop's portal backend, so
// an app cannot draw or answer it.
#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "svc/permission/permission_store.h"

namespace acl::permission {

// Where the portal's files are, most important first.
struct PortalDirs {
  std::vector<std::string> config;   // have portals.conf files
  std::vector<std::string> portals;  // have .portal files
};
PortalDirs portal_dirs();

// The bus name of the backend that shows access dialogs on this desktop, by
// portals.conf and else by the UseIn of the .portal files. `desktops` is
// XDG_CURRENT_DESKTOP. "" when there is none.
std::string access_backend(const PortalDirs& dirs, std::string_view desktops);

// An app's name as it goes into the dialog: one line, without control
// characters and markup, at most 64 bytes. The package name when nothing is
// left.
std::string dialog_name(std::string_view label, const std::string& app);

enum class Answer {
  kGranted,
  kDenied,
  kNone,  // no dialog here, or it was closed without an answer
};

// Shows the dialog and waits for the user, at most five minutes.
Answer show_dialog(const std::string& device,
                   const std::string& app,
                   const std::string& label) noexcept;

// Writes the user's answer for an app to the store's devices table.
bool store_answer(const std::string& device,
                  const std::string& app,
                  bool allow) noexcept;

// Whether the user has refused the app the device once, which is not final: a
// table of a4l's own in the same store, so that the desktop's tools show it and
// clear it.
bool refused_once(const std::string& device, const std::string& app) noexcept;
void set_refused_once(const std::string& device,
                      const std::string& app,
                      bool refused) noexcept;

// Takes every answer about the app out of the store, a first no included: it
// has been uninstalled. Another app's stay.
void forget_answers(const std::string& app) noexcept;

// What ask() calls, for a test to stand in for.
struct Asker {
  DeviceAccess::Query query;
  std::function<Answer(const std::string& device,
                       const std::string& app,
                       const std::string& label)>
      dialog;
  std::function<
      bool(const std::string& device, const std::string& app, bool allow)>
      store;
  std::function<bool(const std::string& device, const std::string& app)>
      refused;
  std::function<
      void(const std::string& device, const std::string& app, bool refused)>
      set_refused;
};

// Whether the app may use the device, with the user asked where the store has
// no answer. A yes is stored, and the second no; the first only as
// refused_once, as Android lets an app ask once more. An entry that says "ask"
// stays, and the user is asked each time. For "accounts" the first no is
// final. Nothing is asked or stored without a
// store. One question at a time.
// `refused_only`: for the app's settings page. The user is asked about what
// they have refused, the final no included, and about nothing else.
bool ask(const Asker& asker,
         const std::string& device,
         const std::string& app,
         const std::string& label,
         bool refused_only = false);

}  // namespace acl::permission
