// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l code; the options are Mesa's documented
// environment variables. No GPL-3.0 sources.
//
// What a4l asks of a Mesa driver before it is loaded.
#pragma once

#include <string>

namespace acl::runtime {

// The PAN_MESA_DEBUG to run with, or "" to leave it alone. `drm_class` is
// /sys/class/drm, `current` the variable's value or null.
//
// Panfrost keeps textures compressed (AFBC), and for each glTexSubImage2D into
// one it unpacks the texture, writes and packs it again, with a GPU flush. A
// browser fills its tiles that way: while Firefox zooms, one frame took the
// GPU up to 557 ms on a Mali-T860, and 27 ms with "noafbc". A value that is
// set already is the user's and is kept.
std::string panfrost_debug(const std::string& drm_class, const char* current);

}  // namespace acl::runtime
