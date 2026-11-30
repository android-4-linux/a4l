// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code; tzset(3) and the /etc/timezone and
// /etc/localtime conventions of Debian and Fedora. No GPL-3.0 sources.
//
// The host's time zone, for an app. Bionic takes it from TZ and Android's
// libcore from a supplier that reads persist.sys.timezone; a4l runs neither the
// device's init nor its RuntimeInit, so without this both fell back to GMT and
// an app's clock read UTC.
#ifndef ACL_RUNTIME_TIME_ZONE_H_
#define ACL_RUNTIME_TIME_ZONE_H_

#include <functional>
#include <string>

namespace acl::runtime {

// The files the host's zone is read from: /etc/localtime and /etc/timezone, or
// ACL_TZ_LOCALTIME_PATH and ACL_TZ_FILE_PATH (for tests, which cannot change
// /etc).
std::string localtime_path();
std::string timezone_file_path();

// Whether a4l chose the app's zone itself (TZ was not set). Only then does it
// follow the host's changes; a TZ given to a4l stays as it is.
void set_time_zone_from_host(bool from_host);
bool time_zone_from_host();

// Watches the files host_time_zone() reads, on a thread of its own for the life
// of the process, and calls `changed` with the zone they name when it is no
// longer `current`: timedatectl, a desktop's settings or an edited link. False
// when it cannot watch (no inotify, no such directory).
bool watch_host_time_zone(std::string current,
                          std::function<void(const std::string&)> changed);

// The host's zone as a zone ID ("Europe/Berlin"): `tz_env` when set (a leading
// ':' dropped), else the zone `localtime` links into a zoneinfo tree, else the
// first line of `etc_timezone`. The link comes first: it is what glibc and
// systemd-timedated use, and timedatectl changes only it, so Debian's
// /etc/timezone can be stale (a Pi 5 had another zone there). Empty when none
// of them says. A value read from a file is taken only if it looks like a zone
// ID: letters, digits, '/', '_', '+', '-', no "..".
std::string host_time_zone(const char* tz_env,
                           const std::string& etc_timezone = "/etc/timezone",
                           const std::string& localtime = "/etc/localtime");

}  // namespace acl::runtime

#endif  // ACL_RUNTIME_TIME_ZONE_H_
