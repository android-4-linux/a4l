// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design; Linux sysfs power_supply and cpu_capacity,
// netlink(7) uevents and sched(7), as the kernel documents them. No GPL-3.0
// sources.
//
// `a4l refresh`: what an update of a4l or its runtime leaves to do for the
// apps installed in the package directory. The broker of the session starts
// it once, as it starts itself.
//   1. An app with no launcher entry, or an entry with no icon or a program
//      that is gone, gets its entry written again. Once per runtime, so an
//      entry the user deletes stays deleted until the next update.
//   2. An app's compiled code is tied to the runtime it was compiled for, and
//      ART ignores it on another. It is compiled again, one app after the
//      other, at idle priority, and only while the device is not running on
//      its battery. To wait for the charger it sleeps on the kernel's own
//      messages; there is no timer.
#pragma once

#include <string>
#include <string_view>

namespace acl::broker {

// What an app's compiled code depends on, as 16 hex digits: the class path
// jar of a4l's own and the boot image `image` (<dir>/boot.art, the files being
// in <dir>/<isa>/). Empty when one of them cannot be read.
std::string runtime_key(const std::string& image,
                        const std::string& hostboot,
                        std::string_view isa);

// The note beside an app's compiled code, oat/<isa>/<name>.key: the runtime it
// was compiled for and the compiler filter.
struct CodeNote {
  std::string key;
  std::string filter;
};
CodeNote read_code_note(const std::string& path);
bool write_code_note(const std::string& path, const CodeNote& note);

// Whether the device runs on its battery: a system battery under `dir`
// (/sys/class/power_supply) is discharging. False for a machine with none.
bool on_battery(const std::string& dir);

// Whether the launcher entry of `package` under `data` ($XDG_DATA_HOME) is to
// be written again: there is none, or it is a4l's and has no icon, or its icon
// file or its program is gone. An entry a4l did not write is left alone.
bool entry_needs_repair(const std::string& data, const std::string& package);

// a4l refresh. The environment is that of the runtime the apps run on
// (runtime_dir_apply). Returns an exit status.
int refresh(const std::string& packages_dir);

// Starts `a4l refresh` in the background; the pid, or -1.
int start_refresh(const std::string& packages_dir,
                  const std::string& socket_path);

}  // namespace acl::broker
