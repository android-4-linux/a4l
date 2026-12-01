// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l dev tool. No GPL-3.0 sources.
//
// acl-camera-probe: the cameras a4l sees, one line each, as an app is told of
// them (index, facing, orientation), then where they came from.
#include <cstdio>

#include "svc/camera/camera.h"

int main() {
  namespace cam = acl::svc::camera;
  const auto& list = cam::cameras();
  for (std::size_t i = 0; i < list.size(); ++i) {
    const auto& c = list[i];
    std::printf("camera %zu: %s facing=%s%s orientation=%d id=%s\n", i,
                c.model.empty() ? "(no model)" : c.model.c_str(),
                c.facing == cam::kFacingBack ? "back" : "front",
                c.external ? " external" : "", c.orientation, c.id.c_str());
  }
  std::printf("%zu camera(s) from %s\n", list.size(), cam::source().c_str());
  return 0;
}
