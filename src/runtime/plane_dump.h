// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design (GL plane present). No GPL-3.0 sources.
//
// ACL_GPU_DUMP for a SurfaceView's GL on the plane. The dump of the window's
// surface (gpu_dmabuf.cpp) has a hole there: the view's frames go to the
// compositor in buffers of their own. They get a file of their own too, since
// an app such as a map draws both, each from its own thread.
//
//   ACL_GPU_DUMP=<file>     the plane's last frame is in <file>.plane
//   ACL_GPU_DUMP_ON=<file>  with it, only the frame swapped once <file>.plane
//                           exists; the file is then removed
#ifndef ACL_RUNTIME_PLANE_DUMP_H
#define ACL_RUNTIME_PLANE_DUMP_H

#include <unistd.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace acl::runtime {

class PlaneDump {
 public:
  // The values of the two variables, or null.
  PlaneDump(const char* file, const char* on)
      : file_(named(file)), on_(named(on)) {}

  bool every_frame() const { return !file_.empty() && on_.empty(); }

  // Whether the frame just swapped is to be dumped. Takes the request.
  bool due() const {
    return !file_.empty() && (on_.empty() || ::unlink(on_.c_str()) == 0);
  }

  // Top-down RGBA to a PPM. Renamed into place, so a reader never sees half a
  // frame.
  bool write(const std::vector<std::uint8_t>& rgba, int w, int h) const {
    if (file_.empty() || w <= 0 || h <= 0)
      return false;
    const std::size_t n =
        static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    if (rgba.size() < n * 4)
      return false;
    std::vector<std::uint8_t> rgb(n * 3);
    for (std::size_t i = 0; i < n; ++i)
      for (std::size_t c = 0; c < 3; ++c)
        rgb[i * 3 + c] = rgba[i * 4 + c];
    const std::string part = file_ + ".part";
    std::FILE* f = std::fopen(part.c_str(), "wb");
    if (f == nullptr)
      return false;
    bool ok = std::fprintf(f, "P6\n%d %d\n255\n", w, h) > 0 &&
              std::fwrite(rgb.data(), 1, rgb.size(), f) == rgb.size();
    ok = std::fclose(f) == 0 && ok;
    ok = ok && std::rename(part.c_str(), file_.c_str()) == 0;
    if (!ok)
      ::unlink(part.c_str());
    return ok;
  }

 private:
  static std::string named(const char* v) {
    return v != nullptr && *v != '\0' ? std::string(v) + ".plane"
                                      : std::string();
  }
  const std::string file_, on_;
};

}  // namespace acl::runtime

#endif  // ACL_RUNTIME_PLANE_DUMP_H
