// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l. dlopen's contract is that of <dlfcn.h>;
// __loader_dlopen and __loader_dladdr are what bionic's libdl.so calls in its
// linker. No GPL-3.0 sources.
//
// dlopen for an app that names a system library by its full path on a device.
// ANGLE opens /system/lib64/libEGL.so so; without it Chrome's GPU process ends
// and no page is drawn. The libraries a4l stands in for lie beside this one.
//
// TARGET code, part of libacl_sysprops.so, which every later library's symbol
// lookup reaches before libdl (acl_system_properties.c).
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

void* __loader_dlopen(const char* name, int flags, const void* caller);
int __loader_dladdr(const void* address, Dl_info* info);

// a4l's library for a path of the device's, in out; or 0.
static int acl_system_lib(const char* path, char* out, size_t cap) {
  static const char* const kDirs[] = {"/system/lib64/", "/vendor/lib64/"};
  const char* base = NULL;
  for (size_t i = 0; i < sizeof(kDirs) / sizeof(kDirs[0]); i++) {
    const size_t n = strlen(kDirs[i]);
    if (strncmp(path, kDirs[i], n) == 0)
      base = path + n;
  }
  if (base == NULL || *base == '\0' || strchr(base, '/') != NULL)
    return 0;
  Dl_info self;
  if (__loader_dladdr((const void*)&acl_system_lib, &self) == 0 ||
      self.dli_fname == NULL)
    return 0;
  const char* slash = strrchr(self.dli_fname, '/');
  if (slash == NULL)
    return 0;
  const int dir = (int)(slash - self.dli_fname);
  const int n = snprintf(out, cap, "%.*s/%s", dir, self.dli_fname, base);
  return n > 0 && (size_t)n < cap && access(out, R_OK) == 0;
}

// The caller's address picks the linker namespace, so it has to be the app's.
__attribute__((visibility("default"))) void* dlopen(const char* name,
                                                    int flags) {
  char own[4096];
  if (name != NULL && acl_system_lib(name, own, sizeof(own)))
    name = own;
  return __loader_dlopen(name, flags, __builtin_return_address(0));
}
