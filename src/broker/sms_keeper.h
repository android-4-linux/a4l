// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design (#695). No GPL-3.0 sources.
//
// broker: the SMS that come while the default SMS app does not run.
//
// On Android the telephony stack is always there and starts the default SMS
// app for each message. Here an app hears of a message only while it runs, and
// another program of the desktop's may take the message from ModemManager
// before the app next starts. The broker is the a4l process that stays, so it
// listens too, and keeps each message in a file of the user's until the app
// with the SMS role takes it (HostSms.java).
//
// Each kept message is told to the user with a desktop notification of its
// own (org.freedesktop.Notifications) that names its sender and not its text.
// Whether the app is opened is the user's to say: a click on a notification
// opens the app with the SMS role, at the conversation with that sender, and
// nothing else does. Taking a notification away is the user's too: a4l never
// closes one.
//
// A message is read only while an app has the SMS role. Text and sender are
// the user's: never logged. Nothing here wakes on a timer: a message, and a
// click, is a D-Bus signal.
#ifndef ACL_BROKER_SMS_KEEPER_H
#define ACL_BROKER_SMS_KEEPER_H

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>

namespace acl::modem {
class IModemBackend;
struct Sms;
}  // namespace acl::modem

namespace acl::notify {
class INotifyBackend;
}  // namespace acl::notify

namespace acl::broker {

// $XDG_DATA_HOME/a4l/telephony/kept, beside the SMS store. Empty where
// neither that nor HOME is set.
std::string default_sms_keep_dir();

// No more files than this are kept; a message that comes then is not.
inline constexpr std::size_t kMaxKeptSms = 500;

// Writes one message to a file of its own in `dir`, which is made if it is
// not there (0700, the file 0600), under a name that sorts by when it came.
// The file is the number, a line feed, the time, a line feed, and the text.
// False when it was not kept: no directory, `max` files there already, a
// number or a time with a line feed in it, or the write failed.
bool keep_sms(const std::string& dir,
              const modem::Sms& sms,
              std::size_t max = kMaxKeptSms);

// A sender as the notification shows it: a North American number, "+1" and
// ten digits or the ten alone, as "(555) 555-0123"; anything else, a number
// of another country or a name, as it came.
std::string sms_sender(const std::string& number);

// The link that opens the conversation with `number` in a text message app,
// "sms:+15555550123"; empty for a sender that is not a phone number.
std::string sms_link(const std::string& number);

// The notification's title for a message from `sender` (sms_sender):
// "Message from <sender>", or "New text message" for one with none.
std::string sms_notice(const std::string& sender);

// Listens for as long as it lives.
class SmsKeeper {
 public:
  // `socket` is the broker's own, which the app is opened through.
  SmsKeeper(std::string dir, std::string socket);
  ~SmsKeeper();
  SmsKeeper(const SmsKeeper&) = delete;
  SmsKeeper& operator=(const SmsKeeper&) = delete;

  // Whether a message that came now would be kept: there is a modem to hear
  // it from and an app has the SMS role. A broker that left then
  // would lose it (broker.h, --idle-exit). Asks the permission store.
  [[nodiscard]] bool watching() const;

 private:
  void kept(const std::string& number);
  void tell();
  bool post(const std::string& number);
  void clicked(std::uint32_t id);

  const std::string socket_;
  bool keeping_ = false;  // has a directory to keep in
  std::unique_ptr<modem::IModemBackend> backend_;
  std::unique_ptr<notify::INotifyBackend> notify_;
  std::mutex mu_;
  // The notifications that are up, and whom each message is from, as it came.
  std::map<std::uint32_t, std::string> notices_;
  // Whom the messages are from that the user is still to be told of, oldest
  // first: there was no notification daemon when they came.
  std::deque<std::string> untold_;
};

}  // namespace acl::broker

#endif  // ACL_BROKER_SMS_KEEPER_H
