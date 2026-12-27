// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l; the kernel's V4L2 and media controller userspace
// API. No GPL-3.0 sources.
#include "svc/camera/focus.h"

#include <fcntl.h>
#include <linux/media.h>
#include <linux/videodev2.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <utility>

#include "log/log.h"

namespace acl::svc::camera {
namespace {

constexpr auto kTag = "acl.svc.camera";

class Fd {
 public:
  explicit Fd(int fd) : fd_(fd) {}
  ~Fd() {
    if (fd_ >= 0)
      ::close(fd_);
  }
  Fd(const Fd&) = delete;
  Fd& operator=(const Fd&) = delete;
  int get() const { return fd_; }
  int release() {
    const int fd = fd_;
    fd_ = -1;
    return fd;
  }

 private:
  int fd_;
};

struct Topology {
  std::vector<media_v2_entity> entities;
  std::vector<media_v2_interface> interfaces;
  std::vector<media_v2_link> links;

  bool read(int fd) {
    media_v2_topology t{};
    if (::ioctl(fd, MEDIA_IOC_G_TOPOLOGY, &t) != 0)
      return false;
    entities.resize(t.num_entities);
    interfaces.resize(t.num_interfaces);
    links.resize(t.num_links);
    t.num_pads = 0;
    t.ptr_pads = 0;
    t.ptr_entities = reinterpret_cast<std::uintptr_t>(entities.data());
    t.ptr_interfaces = reinterpret_cast<std::uintptr_t>(interfaces.data());
    t.ptr_links = reinterpret_cast<std::uintptr_t>(links.data());
    return ::ioctl(fd, MEDIA_IOC_G_TOPOLOGY, &t) == 0;
  }

  bool has_device(const std::vector<std::int64_t>& devices) const {
    return std::any_of(
        interfaces.begin(), interfaces.end(), [&](const auto& i) {
          const dev_t dev = ::makedev(i.devnode.major, i.devnode.minor);
          return std::find(devices.begin(), devices.end(),
                           static_cast<std::int64_t>(dev)) != devices.end();
        });
  }

  // The device number of the lens' node; 0 for no lens that is surely this
  // camera's.
  dev_t lens() const {
    std::vector<std::uint32_t> sensors;
    std::vector<std::uint32_t> lenses;
    for (const auto& e : entities) {
      if (e.function == MEDIA_ENT_F_CAM_SENSOR)
        sensors.push_back(e.id);
      if (e.function == MEDIA_ENT_F_LENS)
        lenses.push_back(e.id);
    }
    if (sensors.size() != 1)
      return 0;
    std::uint32_t id = 0;
    for (const auto& l : links)
      if ((l.flags & MEDIA_LNK_FL_LINK_TYPE) == MEDIA_LNK_FL_ANCILLARY_LINK &&
          l.source_id == sensors[0] &&
          std::find(lenses.begin(), lenses.end(), l.sink_id) != lenses.end())
        id = l.sink_id;
    if (id == 0 && lenses.size() == 1)
      id = lenses[0];
    if (id == 0)
      return 0;
    for (const auto& l : links)
      if ((l.flags & MEDIA_LNK_FL_LINK_TYPE) == MEDIA_LNK_FL_INTERFACE_LINK &&
          l.sink_id == id)
        for (const auto& i : interfaces)
          if (i.id == l.source_id)
            return ::makedev(i.devnode.major, i.devnode.minor);
    return 0;
  }
};

// The search: how many positions the whole way is tried at, and the frames
// after a move that may still show the lens on its way.
constexpr int kCoarse = 10;
constexpr int kFine = 5;
constexpr int kSkip = 2;
// A peak this much above the least sharpness seen is one; less is noise.
constexpr double kPeak = 1.15;
// A pass ends when it is this far down behind its peak.
constexpr double kPast = 0.6;
// Continuous focus: every how many frames it looks, how much the sharpness
// changes in a new scene, and how often in a row that is seen.
constexpr int kLook = 6;
constexpr double kChange = 0.3;
constexpr int kChanged = 3;
// A preview's first frames, while the exposure settles.
constexpr int kSettleFrames = 10;

}  // namespace

std::unique_ptr<Lens> Lens::find(const std::vector<std::int64_t>& devices) {
  for (int n = 0; n < 32; ++n) {
    const std::string node = "/dev/media" + std::to_string(n);
    const Fd media(::open(node.c_str(), O_RDWR | O_CLOEXEC));
    Topology t;
    if (media.get() < 0 || !t.read(media.get()) || !t.has_device(devices))
      continue;
    const dev_t dev = t.lens();
    if (dev == 0)
      return nullptr;
    for (int s = 0; s < 128; ++s) {
      const std::string sub = "/dev/v4l-subdev" + std::to_string(s);
      struct stat st{};
      if (::stat(sub.c_str(), &st) != 0 || st.st_rdev != dev)
        continue;
      Fd fd(::open(sub.c_str(), O_RDWR | O_CLOEXEC));
      v4l2_queryctrl q{};
      q.id = V4L2_CID_FOCUS_ABSOLUTE;
      if (fd.get() < 0 || ::ioctl(fd.get(), VIDIOC_QUERYCTRL, &q) != 0 ||
          q.maximum <= q.minimum) {
        log::w(kTag, "the lens at {} cannot be moved ({})", sub,
               std::strerror(errno));
        return nullptr;
      }
      log::i(kTag, "lens {}: {} to {}", sub, q.minimum, q.maximum);
      return std::unique_ptr<Lens>(
          new Lens(fd.release(), q.minimum, q.maximum));
    }
    return nullptr;
  }
  return nullptr;
}

Lens::~Lens() {
  ::close(fd_);
}

bool Lens::move(int position) {
  v4l2_control c{};
  c.id = V4L2_CID_FOCUS_ABSOLUTE;
  c.value = std::clamp(position, min_, max_);
  return ::ioctl(fd_, VIDIOC_S_CTRL, &c) == 0;
}

double sharpness(const Picture& pic) {
  // The middle third each way, every other row. Two pixels side by side are
  // added, against the noise of a dark picture.
  const unsigned w = pic.width / 3 & ~3U;
  const unsigned h = pic.height / 3;
  const unsigned x0 = pic.width / 3 & ~1U;
  const std::size_t px = pic.uv != nullptr ? 1 : 2;  // YUYV: luma every other
  if (w < 8 || h < 2)
    return 0;
  std::vector<std::uint8_t> row(w * px);
  std::uint64_t sum = 0;
  std::uint64_t energy = 0;
  std::uint64_t count = 0;
  for (unsigned y = h; y < 2 * h; y += 2) {
    // At once: the camera's memory may not be cached.
    std::memcpy(row.data(), pic.y + y * pic.y_stride + x0 * px, row.size());
    int before = row[0] + row[px];
    for (unsigned x = 2; x + 1 < w; x += 2) {
      const int pair = row[x * px] + row[(x + 1) * px];
      const int d = pair - before;
      energy += static_cast<std::uint64_t>(d * d);
      sum += static_cast<std::uint64_t>(pair);
      ++count;
      before = pair;
    }
  }
  if (sum == 0)
    return 0;
  const double mean = static_cast<double>(sum) / static_cast<double>(count);
  return static_cast<double>(energy) / static_cast<double>(count) /
         (mean * mean);
}

FocusSearch::FocusSearch(int min, int max)
    : min_(min), max_(max), position_(min) {}

void FocusSearch::start() {
  state_ = State::Coarse;
  begun_ = false;
  found_ = false;
}

std::optional<int> FocusSearch::abandon() {
  const bool begun = state_ != State::Idle && begun_;
  state_ = State::Idle;
  idle_ = 0;
  reference_ = 0;
  changed_ = 0;
  if (!begun)
    return std::nullopt;
  // Before it has seen anything, the lens is only on its way to the start.
  return go(best_sharpness_ > 0 ? best_ : before_);
}

bool FocusSearch::wants_frame() {
  if (state_ != State::Idle)
    return true;
  return continuous_ && ++idle_ % kLook == 0;
}

std::optional<int> FocusSearch::go(int position) {
  position_ = std::clamp(position, min_, max_);
  skip_ = kSkip;
  return position_;
}

std::optional<int> FocusSearch::settle() {
  found_ = best_sharpness_ > least_ * kPeak;
  state_ = State::Idle;
  idle_ = 0;
  reference_ = 0;
  changed_ = 0;
  return go(best_);
}

std::optional<int> FocusSearch::frame(double sharp) {
  if (state_ == State::Idle) {
    if (skip_ > 0) {
      skip_ = 0;  // looks are kLook frames apart: the lens is there
      return std::nullopt;
    }
    if (reference_ <= 0) {
      reference_ = last_ = sharp;
      return std::nullopt;
    }
    // A new scene, and one that has come to rest.
    const bool other = std::abs(sharp - reference_) > kChange * reference_;
    const bool still = std::abs(sharp - last_) <= kChange * last_;
    last_ = sharp;
    changed_ = other && still ? changed_ + 1 : 0;
    if (changed_ >= kChanged) {
      changed_ = 0;
      start();
    }
    return std::nullopt;
  }
  if (!begun_) {
    begun_ = true;
    step_ = std::max(1, (max_ - min_) / (kCoarse - 1));
    end_ = max_;
    before_ = position_;
    best_ = min_;
    best_sharpness_ = 0;
    least_ = 0;
    tried_.clear();
    return go(min_);
  }
  if (skip_ > 0) {
    --skip_;
    return std::nullopt;
  }
  tried_.emplace_back(position_, sharp);
  if (sharp > best_sharpness_) {
    best_sharpness_ = sharp;
    best_ = position_;
  }
  least_ = least_ > 0 ? std::min(least_, sharp) : sharp;
  const bool past = position_ > best_ && sharp < best_sharpness_ * kPast;
  if (position_ < end_ && !past)
    return go(std::min(position_ + step_, end_));
  if (state_ == State::Fine || best_sharpness_ <= least_ * kPeak)
    return settle();
  // Once more around the peak, in smaller steps.
  state_ = State::Fine;
  const int around = step_;
  step_ = std::max(1, 2 * around / (kFine + 1));
  end_ = std::min(best_ + around - step_, max_);
  return go(best_ - around + step_);
}

Focuser::Focuser(int min, int max, std::function<bool(int)> move)
    : min_(min), move_(std::move(move)), search_(min, max) {}

void Focuser::set_callbacks(std::function<void(bool)> done,
                            std::function<void(bool)> moving) {
  std::lock_guard<std::mutex> lk(mu_);
  done_ = std::move(done);
  moving_ = std::move(moving);
}

// Under mu_, as the two below.
void Focuser::send(std::optional<int> position) {
  if (position && !move_(*position))
    log::w(kTag, "focus: the lens did not move to {}", *position);
}

// Continuous focus starts over, where it is asked for.
void Focuser::follow() {
  locked_ = false;
  const bool on = mode_ == FocusMode::Continuous;
  search_.set_continuous(on);
  if (on && running_)
    search_.start();
}

void Focuser::set_mode(FocusMode mode) {
  std::lock_guard<std::mutex> lk(mu_);
  if (mode == mode_)
    return;
  mode_ = mode;
  asked_ = false;
  send(search_.abandon());
  if (mode == FocusMode::Infinity)
    send(min_);
  follow();
}

void Focuser::begin() {
  std::lock_guard<std::mutex> lk(mu_);
  running_ = true;
  settle_ = kSettleFrames;
  follow();
}

void Focuser::end() {
  std::lock_guard<std::mutex> lk(mu_);
  running_ = false;
  asked_ = false;
  said_moving_ = false;
  send(search_.abandon());
}

std::optional<bool> Focuser::autofocus() {
  std::lock_guard<std::mutex> lk(mu_);
  if (!running_ || mode_ == FocusMode::Infinity)
    return true;
  if (mode_ == FocusMode::Continuous) {
    locked_ = true;
    search_.set_continuous(false);
    if (!search_.searching() && search_.found())
      return true;
  }
  if (!search_.searching())
    search_.start();
  asked_ = true;
  return std::nullopt;
}

void Focuser::cancel() {
  std::lock_guard<std::mutex> lk(mu_);
  if (asked_)
    send(search_.abandon());
  asked_ = false;
  if (locked_) {
    locked_ = false;
    search_.set_continuous(mode_ == FocusMode::Continuous);
  }
}

bool Focuser::wants_frame() {
  std::lock_guard<std::mutex> lk(mu_);
  if (!running_)
    return false;
  if (settle_ > 0) {
    --settle_;
    return false;
  }
  return search_.wants_frame();
}

void Focuser::frame(double sharpness) {
  std::lock_guard<std::mutex> lk(mu_);
  if (!running_)
    return;
  const bool was = search_.searching();
  send(search_.frame(sharpness));
  const bool searching = search_.searching();
  if (was) {
    ++searched_;
    if (!searching) {
      std::string curve;
      for (const auto& [at, s] : search_.tried())
        curve += ' ' + std::to_string(at) + ':' +
                 std::to_string(static_cast<int>(s * 1e5));
      log::d(kTag, "focus: tried{}", curve);
      log::i(kTag, "focus: {} at {} after {} frames, {:.1f} times the least",
             search_.found() ? "found" : "none", search_.best(),
             std::exchange(searched_, 0), search_.gain());
    }
  }
  if (mode_ == FocusMode::Continuous && searching != said_moving_) {
    said_moving_ = searching;
    if (moving_)
      moving_(searching);
  }
  if (asked_ && !searching) {
    asked_ = false;
    if (done_)
      done_(search_.found());
  }
}

}  // namespace acl::svc::camera
