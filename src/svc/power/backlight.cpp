// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code; the kernel's backlight class sysfs ABI,
// interface only (see backlight.h). No GPL-3.0 sources.
#include "svc/power/backlight.h"

#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#include <algorithm>

#include <cerrno>
#include <cstring>
#include <fstream>
#include <string_view>
#include <system_error>
#include <vector>

namespace acl::power {
namespace {

// The first line of a sysfs file as a non-negative number, or -1.
int read_number(const std::filesystem::path& p) {
  std::ifstream in(p);
  long v = -1;
  if (!(in >> v) || v < 0 || v > 1'000'000'000L)
    return -1;
  return static_cast<int>(v);
}

std::string read_word(const std::filesystem::path& p) {
  std::ifstream in(p);
  std::string s;
  in >> s;
  return s;
}

int type_rank(std::string_view type) {
  if (type == "firmware")
    return 0;
  if (type == "platform")
    return 1;
  if (type == "raw")
    return 2;
  return 3;
}

}  // namespace

std::optional<Backlight> find_backlight(const std::filesystem::path& root) {
  std::error_code ec;
  std::vector<std::pair<int, Backlight>> found;
  for (const auto& e : std::filesystem::directory_iterator(root, ec)) {
    const std::filesystem::path& dir = e.path();
    const int max = read_number(dir / "max_brightness");
    if (max <= 0)
      continue;
    found.emplace_back(type_rank(read_word(dir / "type")),
                       Backlight{dir.filename().string(), dir, max});
  }
  if (found.empty())
    return std::nullopt;
  std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) {
    return a.first != b.first ? a.first < b.first
                              : a.second.name < b.second.name;
  });
  return found.front().second;
}

int backlight_to_android(int level, int max) {
  if (max <= 0)
    return 0;
  level = std::clamp(level, 0, max);
  return static_cast<int>((static_cast<long long>(level) * 255 + max / 2) /
                          max);
}

int android_to_backlight(int value, int max) {
  if (max <= 0)
    return 0;
  value = std::clamp(value, 0, 255);
  // Android's dimmest is lit; a backlight's 0 may be off.
  return std::max(
      value > 0 ? 1 : 0,
      static_cast<int>((static_cast<long long>(value) * max + 127) / 255));
}

bool write_backlight(const Backlight& b, int value) {
  std::ofstream out(b.path / "brightness");
  if (!out)
    return false;
  out << android_to_backlight(value, b.max) << '\n';
  out.flush();
  return static_cast<bool>(out);
}

bool watch_backlight(const Backlight& b,
                     const std::function<void(int)>& on_change) {
  std::filesystem::path file = b.path / "actual_brightness";
  std::error_code ec;
  if (!std::filesystem::exists(file, ec))
    file = b.path / "brightness";
  // A regular file is always ready to read: poll would spin on it.
  const std::string canonical =
      std::filesystem::weakly_canonical(file, ec).string();
  if (canonical.rfind("/sys/", 0) != 0)
    return false;
  const int fd = ::open(file.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0)
    return false;
  // The level as of the last read; a sysfs attribute must be read before each
  // poll, or poll returns at once.
  auto level = [&]() -> int {
    char buf[32] = {};
    if (::lseek(fd, 0, SEEK_SET) < 0)
      return -1;
    const ssize_t n = ::read(fd, buf, sizeof(buf) - 1);
    if (n <= 0)
      return -1;
    char* end = nullptr;
    const long v = std::strtol(buf, &end, 10);
    return end == buf || v < 0
               ? -1
               : backlight_to_android(static_cast<int>(v), b.max);
  };
  int last = level();
  while (last >= 0) {
    pollfd p{fd, POLLPRI | POLLERR, 0};
    const int r = ::poll(&p, 1, -1);
    if (r < 0 && errno == EINTR)
      continue;
    if (r <= 0)
      break;
    const int now = level();
    if (now < 0)
      break;
    if (now != last) {
      last = now;
      on_change(now);
    } else {
      // Woken with no change: wait a moment, so that a driver that wakes the
      // poll without cause cannot spin this thread.
      ::usleep(100 * 1000);
    }
  }
  ::close(fd);
  return true;
}

int read_backlight(const Backlight& b) {
  int level = read_number(b.path / "actual_brightness");
  if (level < 0)
    level = read_number(b.path / "brightness");
  return level < 0 ? -1 : backlight_to_android(level, b.max);
}

}  // namespace acl::power
