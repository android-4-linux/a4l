// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l implementation. libsecret (LGPL-2.1) headers supply
// the declarations only. No GPL-3.0 sources.
//
// libsecret, loaded privately at run time instead of linked.
//
// libsecret can be built to use the TPM, and then needs libtss2-esys, which
// needs OpenSSL's libcrypto. Linked, that puts OpenSSL in the global symbol
// scope ahead of the BoringSSL host ART loads, and the first digest an app
// takes faults (see pkg/crypto_dl.h). Manjaro's libsecret is built so.

#ifndef ACL_SVC_KEYSTORE_SECRET_DL_H_
#define ACL_SVC_KEYSTORE_SECRET_DL_H_

#include "acl_config.h"

#if ACL_HAVE_SECRET

#include <libsecret/secret.h>

namespace acl::keystore {

// Every libsecret function the keystore calls. A call that is not routed
// through this table fails at link time, because nothing links libsecret.
#define ACL_SECRET_FUNCS(X)           \
  X(secret_collection_for_alias_sync) \
  X(secret_collection_get_locked)     \
  X(secret_item_get_attributes)       \
  X(secret_password_clear_sync)       \
  X(secret_password_free)             \
  X(secret_password_lookup_sync)      \
  X(secret_password_store_sync)       \
  X(secret_service_get_sync)          \
  X(secret_service_search_sync)       \
  X(secret_service_unlock_sync)

struct Secret {
#define ACL_SECRET_FIELD(name) decltype(&::name) name = nullptr;
  ACL_SECRET_FUNCS(ACL_SECRET_FIELD)
#undef ACL_SECRET_FIELD
};

// The table, or null if libsecret-1.so.0 is absent or lacks one of the
// functions. Loaded once on first call; thread-safe; never unloaded.
const Secret* secret() noexcept;

}  // namespace acl::keystore

#endif  // ACL_HAVE_SECRET
#endif  // ACL_SVC_KEYSTORE_SECRET_DL_H_
