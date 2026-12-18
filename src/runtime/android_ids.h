// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l; the names and numbers are Android's public user and
// group ids (AOSP android_filesystem_config.h, Apache-2.0). No GPL-3.0 sources.
#ifndef ACL_RUNTIME_ANDROID_IDS_H
#define ACL_RUNTIME_ANDROID_IDS_H

#include <charconv>
#include <string_view>
#include <utility>

namespace acl::runtime {

// The number of an Android user or group name, as android.os.Process
// getUidForName and getGidForName give it: a system name ("inet"), an app's
// ("u0_a12"), its cache group ("u0_a12_cache"), or a number in digits. -1 for
// a name Android does not have. The host's own users and groups are not asked:
// the same name has another number there.
inline int android_id(std::string_view name) {
  static constexpr std::pair<std::string_view, int> kIds[] = {
      {"root", 0},           {"system", 1000},       {"radio", 1001},
      {"bluetooth", 1002},   {"graphics", 1003},     {"input", 1004},
      {"audio", 1005},       {"camera", 1006},       {"log", 1007},
      {"wifi", 1010},        {"adb", 1011},          {"install", 1012},
      {"media", 1013},       {"dhcp", 1014},         {"sdcard_rw", 1015},
      {"vpn", 1016},         {"keystore", 1017},     {"usb", 1018},
      {"drm", 1019},         {"gps", 1021},          {"media_rw", 1023},
      {"mtp", 1024},         {"nfc", 1027},          {"sdcard_r", 1028},
      {"sdcard_pics", 1033}, {"sdcard_av", 1034},    {"sdcard_all", 1035},
      {"ext_data_rw", 1078}, {"ext_obb_rw", 1079},   {"shell", 2000},
      {"cache", 2001},       {"diag", 2002},         {"net_bt_admin", 3001},
      {"net_bt", 3002},      {"inet", 3003},         {"net_raw", 3004},
      {"net_admin", 3005},   {"net_bw_stats", 3006}, {"net_bw_acct", 3007},
      {"readproc", 3009},    {"wakelock", 3010},     {"uhid", 3011},
      {"everybody", 9997},   {"misc", 9998},         {"nobody", 9999},
  };
  for (const auto& [known, id] : kIds) {
    if (known == name)
      return id;
  }
  // Digits alone, up to `max`; -1 otherwise.
  const auto number = [](std::string_view s, int max) {
    int v = -1;
    const char* end = s.data() + s.size();
    const auto [p, ec] = std::from_chars(s.data(), end, v);
    return ec == std::errc{} && p == end && v >= 0 && v <= max ? v : -1;
  };
  int first = 10000;
  if (std::string_view rest = name; rest.starts_with("u0_a")) {
    rest.remove_prefix(4);
    if (rest.ends_with("_cache")) {
      rest.remove_suffix(6);
      first = 20000;
    }
    const int app = number(rest, 9999);
    return app < 0 ? -1 : first + app;
  }
  return number(name, 0x7fffffff);
}

}  // namespace acl::runtime

#endif  // ACL_RUNTIME_ANDROID_IDS_H
