// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l; dlopen(3). No GPL-3.0 sources.
#ifndef ACL_SVC_CAMERA_SOURCE_H
#define ACL_SVC_CAMERA_SOURCE_H

#include <string>
#include <vector>

#include "svc/camera/module.h"

namespace acl::svc::camera {

// The camera module, loaded on the first call and kept; nullptr without one
// that this system can load, with the reason in *why.
const acl_camera_module* module(std::string* why);

// The module files in the folders `dirs`, in the order to try them: the folders
// in theirs, and within one the names libacl-camera*.so backwards, the newer
// libcamera's before the older's.
std::vector<std::string> module_files(const std::vector<std::string>& dirs);

}  // namespace acl::svc::camera

#endif  // ACL_SVC_CAMERA_SOURCE_H
