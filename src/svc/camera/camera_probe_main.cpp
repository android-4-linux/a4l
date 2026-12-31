// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l dev tool. No GPL-3.0 sources.
//
// acl-camera-probe: the cameras a4l sees, one line each, as an app is told of
// them (index, facing, orientation), then where they came from. With --open,
// each is opened as Camera.open opens it and its Camera.Parameters printed.
// With --hold, camera 0 shows a 1280x720 preview, is closed while the last
// frame is still held, as a view holds the one it shows, and what is left of it
// is printed: the threads and camera devices the process has more than before,
// and whether the frame can still be read. Its picture is not kept or printed.
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "svc/camera/camera.h"
#include "svc/camera/preview.h"
#include "svc/camera/source.h"

namespace {

struct Held {
  std::ptrdiff_t threads = 0;
  std::ptrdiff_t devices = 0;
};

Held now() {
  namespace fs = std::filesystem;
  Held h;
  std::error_code ec;
  h.threads = std::distance(fs::directory_iterator("/proc/self/task", ec),
                            fs::directory_iterator());
  for (const auto& f : fs::directory_iterator("/proc/self/fd", ec)) {
    const std::string to = fs::read_symlink(f.path(), ec).string();
    if (to.starts_with("/dev/video") || to.starts_with("/dev/media") ||
        to.starts_with("/dev/v4l-subdev"))
      ++h.devices;
  }
  return h;
}

int hold() {
  namespace cam = acl::svc::camera;
  // The libraries under libcamera may start threads of their own as they are
  // loaded (LTTng's do), and keep them.
  cam::module(nullptr);
  const Held before = now();
  if (cam::cameras().empty()) {
    std::printf("hold: no camera\n");
    return 1;
  }
  int error = 0;
  std::unique_ptr<cam::Session> s = cam::Session::open(0, &error);
  if (!s || !s->set_parameters("preview-size=1280x720")) {
    std::printf("hold: camera 0 does not open at 1280x720 (%d)\n", error);
    return 1;
  }
  std::mutex mu;
  std::condition_variable there;
  std::optional<acl::gfx::DmabufFrame> last;
  s->show_on([&](const acl::gfx::DmabufFrame& f, std::int64_t) {
    const std::lock_guard<std::mutex> lk(mu);
    last = f;
    there.notify_one();
  });
  if (!s->start_preview({})) {
    std::printf("hold: no preview\n");
    return 1;
  }
  {
    std::unique_lock<std::mutex> lk(mu);
    if (!there.wait_for(lk, std::chrono::seconds(5),
                        [&] { return last.has_value(); })) {
      std::printf("hold: no frame\n");
      return 1;
    }
  }
  s.reset();
  // A thread that was joined may be listed for a moment more.
  Held after = now();
  for (int i = 0; i < 20 && after.threads > before.threads; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    after = now();
  }
  const std::size_t size = std::size_t{last->width} * last->height;
  void* at = ::mmap(nullptr, size, PROT_READ, MAP_SHARED, last->fd, 0);
  unsigned brightest = 0;
  if (at != MAP_FAILED) {
    const auto* y = static_cast<const std::uint8_t*>(at);
    brightest = *std::max_element(y, y + size);
    ::munmap(at, size);
  }
  std::printf("hold: threads +%td devices +%td frame %s\n",
              after.threads - before.threads, after.devices - before.devices,
              at == MAP_FAILED ? "unmapped"
              : brightest > 0  ? "read"
                               : "empty");
  last.reset();
  // And the camera opens again after it.
  std::printf("hold: opens again: %s\n",
              cam::Session::open(0, &error) ? "yes" : "no");
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc > 1 && std::strcmp(argv[1], "--hold") == 0)
    return hold();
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
