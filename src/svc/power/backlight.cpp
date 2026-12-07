// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code; the kernel's backlight class sysfs ABI,
// interface only (see backlight.h). No GPL-3.0 sources.
#include "svc/power/backlight.h"

#include <algorithm>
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
  return static_cast<int>((static_cast<long long>(value) * max + 127) / 255);
}

bool write_backlight(const Backlight& b, int value) {
  std::ofstream out(b.path / "brightness");
  if (!out)
    return false;
  out << android_to_backlight(value, b.max) << '\n';
  out.flush();
  return static_cast<bool>(out);
}

int read_backlight(const Backlight& b) {
  int level = read_number(b.path / "actual_brightness");
  if (level < 0)
    level = read_number(b.path / "brightness");
  return level < 0 ? -1 : backlight_to_android(level, b.max);
}

}  // namespace acl::power
