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

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <fmt/format.h>

#include "log/log.h"
#include "svc/modem/modem_backend.h"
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

SmsKeeper::SmsKeeper(std::string dir) : backend_(modem::make_modem_backend()) {
  if (dir.empty())
    return;
  modem::SmsSink sink;
  // Asked before a message is read: with no default SMS app none is.
  sink.wanted = [] { return permission::any_app_allowed("sms-app"); };
  sink.deliver = [dir = std::move(dir)](const modem::Sms& sms) {
    if (keep_sms(dir, sms))
      log::i(kTag, "an SMS is kept for the default SMS app");
    else
      log::w(kTag, "an SMS could not be kept for the default SMS app");
  };
  backend_->set_sms_sink(std::move(sink));
}

SmsKeeper::~SmsKeeper() {
  backend_->set_sms_sink({});
}

}  // namespace acl::broker
