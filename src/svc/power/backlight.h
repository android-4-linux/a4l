// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code; the kernel's backlight class sysfs ABI
// (Documentation/ABI/stable/sysfs-class-backlight: brightness,
// actual_brightness, max_brightness, type), interface only. Android's
// Settings.System.SCREEN_BRIGHTNESS range (0-255) from the SDK documentation.
// No GPL-3.0 sources.
//
// The screen's brightness, from the host's backlight. A laptop's or a panel's
// (a Raspberry Pi's DSI display) is a device under /sys/class/backlight that
// anyone may read; the session's user may set it through logind. An external
// monitor has none there, and its brightness is not offered.
#ifndef ACL_SVC_POWER_BACKLIGHT_H
#define ACL_SVC_POWER_BACKLIGHT_H

#include <filesystem>
#include <functional>
#include <optional>
#include <string>

namespace acl::power {

// Android's brightness when the host has no backlight: AOSP's default.
inline constexpr int kDefaultScreenBrightness = 102;

struct Backlight {
  std::string name;            // its directory's name, which logind takes
  std::filesystem::path path;  // that directory
  int max = 0;                 // max_brightness, > 0
};

// The backlight the screen's brightness is set through, under `root`: of
// those with a max_brightness above 0, the first of type "firmware", else of
// "platform", else of "raw", as the kernel's documentation tells a program to
// choose. In name order where several have one type. None where there is no
// such device.
std::optional<Backlight> find_backlight(
    const std::filesystem::path& root = "/sys/class/backlight");

// A level of a backlight of `max` steps on Android's 0-255 scale, and back.
// Rounded to the nearest, but a value above 0 is a level above 0;
// out-of-range values are clamped.
int backlight_to_android(int level, int max);
int android_to_backlight(int value, int max);

// The backlight's brightness on Android's scale (actual_brightness where the
// driver has it, else brightness), or -1 where it cannot be read.
int read_backlight(const Backlight& b);

// Set it from Android's scale by writing its brightness file, which the
// session's user may do where the file's group is one of theirs (the "video"
// group, on Raspberry Pi OS). False where the write fails.
bool write_backlight(const Backlight& b, int value);

// Wait for the backlight's level to change and call `on_change` with it, on
// Android's scale, for as long as the file can be read: the calling thread
// blocks here. The kernel's backlight class tells a poll(2) on
// actual_brightness of each change, whether made through its brightness file,
// by logind or by a brightness key. A file that is not a sysfs attribute is not
// watched: false at once.
bool watch_backlight(const Backlight& b,
                     const std::function<void(int)>& on_change);

}  // namespace acl::power

#endif  // ACL_SVC_POWER_BACKLIGHT_H
