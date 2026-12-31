// SPDX-License-Identifier: Apache-2.0
// Provenance: the kernel's rfkill interface
// (Documentation/driver-api/rfkill.rst and <linux/rfkill.h>). No GPL-3.0
// sources.
#ifndef ACL_SVC_BLUETOOTH_RFKILL_H
#define ACL_SVC_BLUETOOTH_RFKILL_H

namespace acl::bt {

// Lifts the soft block of the host's Bluetooth radios: a desktop that switches
// Bluetooth off may set it, and BlueZ then refuses to power the adapter. False
// where /dev/rfkill may not be written to, which it is by the user of the
// seat. ACL_RFKILL_DEVICE names a file to use in its place, for tests.
bool lift_bluetooth_block() noexcept;

}  // namespace acl::bt

#endif  // ACL_SVC_BLUETOOTH_RFKILL_H
