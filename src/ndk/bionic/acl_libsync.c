// SPDX-License-Identifier: Apache-2.0
// Provenance: signatures from the NDK <android/sync.h> stable API and the
// ioctls of <linux/sync_file.h> (AOSP bionic's UAPI headers). No GPL-3.0
// sources.
//
// Staged as bionic libsync.so: the NDK's calls on sync_file fences, which are
// file descriptors the kernel's own ioctls work on. Firefox's libxul.so needs
// sync_merge to load.
#include <errno.h>
#include <linux/sync_file.h>
#include <poll.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>

#define EXPORT __attribute__((visibility("default")))

static int retry_ioctl(int fd, unsigned long request, void* arg) {
  int r;
  do {
    r = ioctl(fd, request, arg);
  } while (r == -1 && (errno == EINTR || errno == EAGAIN));
  return r;
}

EXPORT int32_t sync_merge(const char* name, int32_t fd1, int32_t fd2) {
  struct sync_merge_data data;
  memset(&data, 0, sizeof data);
  strlcpy(data.name, name != NULL ? name : "", sizeof data.name);
  data.fd2 = fd2;
  return retry_ioctl(fd1, SYNC_IOC_MERGE, &data) < 0 ? -1 : data.fence;
}

EXPORT struct sync_file_info* sync_file_info(int32_t fd) {
  struct sync_file_info head;
  memset(&head, 0, sizeof head);
  if (retry_ioctl(fd, SYNC_IOC_FILE_INFO, &head) < 0)
    return NULL;
  // The fences come after the head, in the one block sync_file_info_free frees.
  const uint32_t n = head.num_fences;
  struct sync_file_info* info =
      calloc(1, sizeof *info + (size_t)n * sizeof(struct sync_fence_info));
  if (info == NULL)
    return NULL;
  if (n != 0) {
    info->num_fences = n;
    info->sync_fence_info = (uint64_t)(uintptr_t)(info + 1);
    if (retry_ioctl(fd, SYNC_IOC_FILE_INFO, info) < 0) {
      free(info);
      return NULL;
    }
  } else {
    *info = head;
  }
  return info;
}

EXPORT void sync_file_info_free(struct sync_file_info* info) {
  free(info);
}

EXPORT int sync_wait(int fd, int timeout_ms) {
  struct pollfd p = {.fd = fd, .events = POLLIN};
  if (fd < 0) {
    errno = EINVAL;
    return -1;
  }
  int r;
  do {
    r = poll(&p, 1, timeout_ms);
    if (r > 0) {
      if ((p.revents & (POLLERR | POLLNVAL)) == 0)
        return 0;
      errno = EINVAL;
      return -1;
    }
    if (r == 0) {
      errno = ETIME;
      return -1;
    }
  } while (errno == EINTR || errno == EAGAIN);
  return -1;
}
