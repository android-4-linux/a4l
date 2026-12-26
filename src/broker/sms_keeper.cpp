// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design (#695); POSIX open(2), rename(2). No GPL-3.0
// sources.
#include "broker/sms_keeper.h"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <string_view>
#include <utility>
#include <vector>

#include <dirent.h>
#include <fcntl.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <fmt/format.h>

#include "log/log.h"
#include "svc/modem/modem_backend.h"
#include "svc/notify/notify_backend.h"
#include "svc/permission/permission_store.h"

namespace acl::broker {

namespace {

constexpr std::string_view kTag = "acl.broker";
constexpr std::string_view kSuffix = ".sms";
// A text in many parts is some thousand characters; this is far past any.
constexpr std::size_t kMaxText = 64 * 1024;
constexpr std::size_t kMaxField = 256;

// mkdir -p, each new directory the user's alone.
bool make_dirs(const std::string& dir) {
  for (std::size_t at = 1; at <= dir.size(); ++at) {
    if (at != dir.size() && dir[at] != '/')
      continue;
    const std::string part = dir.substr(0, at);
    if (::mkdir(part.c_str(), 0700) != 0 && errno != EEXIST)
      return false;
  }
  return true;
}

std::size_t kept(const std::string& dir) {
  DIR* d = ::opendir(dir.c_str());
  if (d == nullptr)
    return 0;
  std::size_t n = 0;
  while (const dirent* e = ::readdir(d)) {
    if (std::string_view(e->d_name).ends_with(kSuffix))
      ++n;
  }
  ::closedir(d);
  return n;
}

bool write_all(int fd, std::string_view data) {
  while (!data.empty()) {
    const ssize_t n = ::write(fd, data.data(), data.size());
    if (n < 0) {
      if (errno == EINTR)
        continue;
      return false;
    }
    data.remove_prefix(static_cast<std::size_t>(n));
  }
  return true;
}

}  // namespace

std::string default_sms_keep_dir() {
  if (const char* data = std::getenv("XDG_DATA_HOME");
      data != nullptr && *data == '/')
    return std::string(data) + "/a4l/telephony/kept";
  if (const char* home = std::getenv("HOME"); home != nullptr && *home == '/')
    return std::string(home) + "/.local/share/a4l/telephony/kept";
  return {};
}

bool keep_sms(const std::string& dir, const modem::Sms& sms, std::size_t max) {
  static std::atomic<unsigned> seq{0};
  if (dir.empty() || dir.front() != '/' || sms.text.empty() ||
      sms.text.size() > kMaxText || sms.number.size() > kMaxField ||
      sms.time.size() > kMaxField ||
      sms.number.find('\n') != std::string::npos ||
      sms.time.find('\n') != std::string::npos)
    return false;
  if (!make_dirs(dir) || kept(dir) >= max)
    return false;
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::system_clock::now().time_since_epoch())
                      .count();
  // Milliseconds in 15 digits sort as they count; the rest keeps two that
  // come in one millisecond, or from two brokers, apart and in order.
  const std::string name =
      fmt::format("{:015}-{}-{:06}", ms, ::getpid(), seq.fetch_add(1));
  const std::string tmp = dir + "/." + name + ".part";
  const std::string path = dir + "/" + name + std::string(kSuffix);
  const int fd = ::open(
      tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
  if (fd < 0)
    return false;
  const bool ok = write_all(fd, sms.number) && write_all(fd, "\n") &&
                  write_all(fd, sms.time) && write_all(fd, "\n") &&
                  write_all(fd, sms.text) && ::fsync(fd) == 0;
  // The name it is read by appears only once it is whole.
  if (::close(fd) != 0 || !ok || ::rename(tmp.c_str(), path.c_str()) != 0) {
    ::unlink(tmp.c_str());
    return false;
  }
  return true;
}

std::string sms_sender(const std::string& number) {
  std::string_view digits = number;
  if (digits.starts_with("+1"))
    digits.remove_prefix(2);
  if (digits.size() != 10 ||
      digits.find_first_not_of("0123456789") != std::string_view::npos)
    return number;
  return fmt::format("({}) {}-{}", digits.substr(0, 3), digits.substr(3, 3),
                     digits.substr(6));
}

std::string sms_link(const std::string& number) {
  const std::string_view digits =
      std::string_view(number).substr(number.starts_with('+') ? 1 : 0);
  if (digits.empty() || digits.size() > 20 ||
      digits.find_first_not_of("0123456789") != std::string_view::npos)
    return {};
  return "sms:" + number;
}

std::string sms_notice(const std::string& sender) {
  return sender.empty() ? std::string("New text message")
                        : fmt::format("Message from {}", sender);
}

SmsKeeper::SmsKeeper(std::string dir, std::string socket)
    : socket_(std::move(socket)), backend_(modem::make_modem_backend()) {
  if (dir.empty())
    return;
  keeping_ = true;
  notify_ = notify::make_notify_backend();
  notify_->set_sink([this](const notify::NotifyEvent& e) {
    if (e.kind == notify::NotifyEvent::Kind::kActionInvoked) {
      clicked(e.id);
      return;
    }
    if (e.kind == notify::NotifyEvent::Kind::kAvailable) {
      tell();
      return;
    }
    if (e.kind == notify::NotifyEvent::Kind::kGone) {
      // The next daemon gives the same ids again, for others' notifications.
      std::lock_guard<std::mutex> lk(mu_);
      notices_.clear();
      return;
    }
    // The user closed it, or the shell did.
    std::lock_guard<std::mutex> lk(mu_);
    if (notices_.erase(e.id) != 0)
      log::i(kTag, "an SMS notification was closed (reason {})", e.reason);
  });
  modem::SmsSink sink;
  // Asked before a message is read: with no default SMS app none is.
  sink.wanted = [] { return permission::any_app_allowed("sms-app"); };
  sink.deliver = [this, dir = std::move(dir)](const modem::Sms& sms) {
    if (!keep_sms(dir, sms)) {
      log::w(kTag, "an SMS could not be kept for the default SMS app");
      return;
    }
    log::i(kTag, "an SMS is kept for the default SMS app");
    kept(sms.number);
  };
  backend_->set_sms_sink(std::move(sink));
}

bool SmsKeeper::watching() const {
  return keeping_ && backend_ != nullptr && backend_->snapshot().present &&
         permission::any_app_allowed("sms-app");
}

SmsKeeper::~SmsKeeper() {
  backend_->set_sms_sink({});
  if (notify_)
    notify_->set_sink({});
  notify_.reset();  // its thread is done before what it reads goes
}

// A notification of its own for each message. The text is not in it, as it
// shows on a locked screen too; the sender is, and goes to the notification
// daemon and nowhere else.
void SmsKeeper::kept(const std::string& number) {
  {
    std::lock_guard<std::mutex> lk(mu_);
    if (untold_.size() >= kMaxKeptSms)
      return;
    untold_.push_back(number);
  }
  tell();
}

// Tells of what is untold, while there is a daemon that takes it. Called for a
// message that came and for a daemon that came, on a thread each.
void SmsKeeper::tell() {
  for (;;) {
    if (!notify_->available())
      return;  // told when one comes
    std::string number;
    {
      std::lock_guard<std::mutex> lk(mu_);
      if (untold_.empty())
        return;
      number = std::move(untold_.front());
      untold_.pop_front();
    }
    if (post(number))
      continue;
    // Refused, or the daemon left meanwhile. One that is there and refuses is
    // not asked over and over.
    std::lock_guard<std::mutex> lk(mu_);
    untold_.push_front(std::move(number));
    return;
  }
}

bool SmsKeeper::post(const std::string& number) {
  const std::vector<std::string> apps = permission::apps_allowed("sms-app");
  notify::NotifyContent c;
  c.app = "a4l";
  c.summary = sms_notice(sms_sender(number));
  c.actions.emplace_back("default", "Open");
  // Until the user closes it: one the shell lets run out can no longer be
  // clicked.
  c.persistent = true;
  // The app's own name and icon, where the shell knows its desktop entry.
  if (!apps.empty())
    c.desktop_entry = apps.front();
  // Not under the lock: the answer comes on the thread its signals come on.
  const std::uint32_t id = notify_->notify(c);
  if (id == 0)
    return false;
  std::lock_guard<std::mutex> lk(mu_);
  // No more are remembered than messages are kept; a click on one that is
  // not opens nothing.
  if (notices_.size() < kMaxKeptSms)
    notices_[id] = number;
  return true;
}

// The user clicked the notification: the app with the SMS role is opened, as
// its launcher entry opens it (`a4l open`, through this broker's socket).
void SmsKeeper::clicked(std::uint32_t id) {
  std::string link;
  {
    std::lock_guard<std::mutex> lk(mu_);
    const auto it = notices_.find(id);
    if (it == notices_.end())
      return;
    link = sms_link(it->second);
    notices_.erase(it);
  }
  const std::vector<std::string> apps = permission::apps_allowed("sms-app");
  if (apps.empty()) {
    log::w(kTag, "the SMS notification was clicked; no app has the SMS role");
    return;
  }
  std::string package = apps.front();
  std::string open = "open";
  std::string socket = "--socket=" + socket_;
  char exe[] = "/proc/self/exe";
  char* const argv[] = {exe, open.data(), package.data(), socket.data(),
                        nullptr};
  // The conversation with the sender. In the environment and not an
  // argument: any user can read a command line.
  std::vector<std::string> vars;
  for (char** e = environ; *e != nullptr; ++e) {
    if (std::string_view(*e).rfind("ACL_OPEN_VIEW=", 0) != 0)
      vars.emplace_back(*e);
  }
  if (!link.empty())
    vars.push_back("ACL_OPEN_VIEW=" + link);
  std::vector<char*> envp;
  envp.reserve(vars.size() + 1);
  for (std::string& v : vars)
    envp.push_back(v.data());
  envp.push_back(nullptr);
  pid_t pid = 0;
  if (::posix_spawn(&pid, exe, nullptr, nullptr, argv, envp.data()) != 0) {
    log::w(kTag, "the SMS notification was clicked; {} could not be opened",
           package);
    return;
  }
  log::i(kTag, "the SMS notification was clicked: opening {}", package);
  // It asks this broker and leaves; the broker's own loop may collect it
  // first, which is as good.
  int status = 0;
  while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
}

}  // namespace acl::broker
