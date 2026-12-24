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
// A message is read only while an app has the SMS role. Text and sender are
// the user's: never logged. Nothing here wakes on a timer: a message is a
// D-Bus signal.
#ifndef ACL_BROKER_SMS_KEEPER_H
#define ACL_BROKER_SMS_KEEPER_H

#include <cstddef>
#include <memory>
#include <string>

namespace acl::modem {
class IModemBackend;
struct Sms;
}  // namespace acl::modem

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

// Listens for as long as it lives.
class SmsKeeper {
 public:
  explicit SmsKeeper(std::string dir);
  ~SmsKeeper();
  SmsKeeper(const SmsKeeper&) = delete;
  SmsKeeper& operator=(const SmsKeeper&) = delete;

 private:
  std::unique_ptr<modem::IModemBackend> backend_;
};

}  // namespace acl::broker

#endif  // ACL_BROKER_SMS_KEEPER_H
