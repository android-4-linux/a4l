// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design. No GPL-3.0 sources.
//
// The package directory: where an install session puts a package
// (framework/acl_host AppInstaller), as
//   <dir>/<package>/<version code>/{base.apk, split_*.apk, package.properties}
// The broker reads it to tell apps which packages are installed.
#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace acl::broker {

// $ACL_PACKAGES_DIR, else $XDG_DATA_HOME/a4l/packages, else
// $HOME/.local/share/a4l/packages; empty when none of them is set to an
// absolute path.
std::string default_packages_dir();

// The base APK of the newest version of `package` installed in `dir`: the
// highest version code whose directory has a description and a base.apk that
// are regular files. Empty when there is none, or `dir` is empty.
std::string installed_apk(const std::string& dir, const std::string& package);

// The splits installed beside the base APK at `base_apk`: the split_*.apk
// that are regular files in its directory, sorted, joined with ':' as
// ACL_SPLIT_APKS takes them. Empty when there are none.
std::string installed_splits(const std::string& base_apk);

// The package that installed `package`, as the description of its newest
// version in `dir` names it ("installer="). Empty when the package is not
// installed or the description names none.
std::string installed_installer(const std::string& dir,
                                const std::string& package);

// The WebView an app is to use, of the one a4l was given (`given`, the path of
// an APK, may be empty) and Google's as the Play Store installs and updates it
// in `dir`: the installed one where Google signed it, it has an engine for
// `abi`, and its version code is the higher, else `given`. Every WebView
// numbers its versions the same way, so the two compare.
std::string newest_webview(const std::string& dir,
                           const std::string& given,
                           std::string_view abi);

// Takes every version of `package` out of `dir`: the package's directory is
// moved aside under the lock installs hold, to a name of its own in `dir`
// that AppInstaller sweeps away should it be left. The package is not
// installed from then on, and the path returned is the caller's to delete,
// which for a large app takes time. Empty when the package is not there, an
// install holds the lock, or it cannot be moved.
std::string set_aside_installed(const std::string& dir,
                                const std::string& package);

// set_aside_installed, and what was set aside deleted before it returns.
bool remove_installed(const std::string& dir, const std::string& package);

// The packages installed in `dir`, sorted; at most `limit` of them.
std::vector<std::string> installed_packages(const std::string& dir,
                                            std::size_t limit);

}  // namespace acl::broker
