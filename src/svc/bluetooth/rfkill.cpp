// SPDX-License-Identifier: Apache-2.0
// Provenance: the kernel's rfkill interface
// (Documentation/driver-api/rfkill.rst and <linux/rfkill.h>). No GPL-3.0
// sources.
#include "svc/bluetooth/rfkill.h"

#include <fcntl.h>
#include <linux/rfkill.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <string_view>

#include "log/log.h"

namespace acl::bt {

bool lift_bluetooth_block() noexcept {
  constexpr std::string_view kTag = "svc.bluetooth";
  const char* path = std::getenv("ACL_RFKILL_DEVICE");
  if (path == nullptr || *path == '\0')
    path = "/dev/rfkill";
  const int fd = ::open(path, O_WRONLY | O_CLOEXEC | O_NONBLOCK);
  if (fd < 0) {
    log::w(kTag, "cannot lift Bluetooth's block: {}: {}", path,
           std::strerror(errno));
    return false;
  }
  rfkill_event event{};
  event.type = RFKILL_TYPE_BLUETOOTH;
  event.op = RFKILL_OP_CHANGE_ALL;
  event.soft = 0;
  const ssize_t n = ::write(fd, &event, sizeof event);
  const int error = errno;
  ::close(fd);
  if (n != static_cast<ssize_t>(sizeof event)) {
    log::w(kTag, "cannot lift Bluetooth's block: {}", std::strerror(error));
    return false;
  }
  return true;
}

}  // namespace acl::bt
