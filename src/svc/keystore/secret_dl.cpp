// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l implementation. No GPL-3.0 sources.

#include "svc/keystore/secret_dl.h"

#if ACL_HAVE_SECRET

#include <dlfcn.h>

#if defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || \
    __has_feature(memory_sanitizer)
#define ACL_KEYSTORE_SANITIZED 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define ACL_KEYSTORE_SANITIZED 1
#endif

namespace acl::keystore {

namespace {

constexpr char kSoname[] = "libsecret-1.so.0";

const Secret* load() noexcept {
  // RTLD_DEEPBIND: the OpenSSL libsecret may bring binds to itself, not to the
  // BoringSSL that ART may have loaded by now. Sanitizer runtimes reject it.
  int flags = RTLD_NOW | RTLD_LOCAL;
#if !defined(ACL_KEYSTORE_SANITIZED)
  flags |= RTLD_DEEPBIND;
#endif
  void* handle = ::dlopen(kSoname, flags);
  if (handle == nullptr)
    return nullptr;
  static Secret table;
#define ACL_SECRET_LOAD(name)                                                  \
  table.name = reinterpret_cast<decltype(table.name)>(::dlsym(handle, #name)); \
  if (table.name == nullptr)                                                   \
    return nullptr;
  ACL_SECRET_FUNCS(ACL_SECRET_LOAD)
#undef ACL_SECRET_LOAD
  return &table;
}

}  // namespace

const Secret* secret() noexcept {
  static const Secret* const instance = load();
  return instance;
}

}  // namespace acl::keystore

#endif  // ACL_HAVE_SECRET
