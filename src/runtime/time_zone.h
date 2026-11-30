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

#include <string>

namespace acl::runtime {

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
