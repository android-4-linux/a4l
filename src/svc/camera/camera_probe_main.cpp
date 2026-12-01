// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l dev tool. No GPL-3.0 sources.
//
// acl-camera-probe: the cameras a4l sees, one line each, as an app is told of
// them (index, facing, orientation), then where they came from. With --open,
// each is opened as Camera.open opens it and its Camera.Parameters printed.
#include <cstdio>
#include <cstring>

#include "svc/camera/camera.h"

int main(int argc, char** argv) {
  const bool open = argc > 1 && std::strcmp(argv[1], "--open") == 0;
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
  for (std::size_t i = 0; open && i < list.size(); ++i) {
    int error = 0;
    auto s = cam::Session::open(static_cast<int>(i), &error);
    if (!s) {
      std::printf("camera %zu: open failed (%d)\n", i, error);
      continue;
    }
    for (const auto& [k, v] : cam::unflatten(s->parameters()))
      std::printf("camera %zu: %s=%s\n", i, k.c_str(), v.c_str());
  }
  return 0;
}
