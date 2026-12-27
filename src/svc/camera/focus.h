// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l; the kernel's V4L2 and media controller userspace
// API (V4L2_CID_FOCUS_ABSOLUTE, MEDIA_IOC_G_TOPOLOGY). No GPL-3.0 sources.
//
// Focus for a camera whose lens libcamera does not move: the lens itself, how
// sharp a picture is, and the search for the position it is sharpest at.
#ifndef ACL_SVC_CAMERA_FOCUS_H
#define ACL_SVC_CAMERA_FOCUS_H

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

#include "svc/camera/picture.h"

namespace acl::svc::camera {

// A focus motor. It keeps its position, and its power, while this lives.
class Lens {
 public:
  // The lens of the camera whose device numbers are `devices` (libcamera's
  // SystemDevices): the one the kernel links to its sensor or, where it links
  // none, the only one beside the only sensor of the same media device.
  // nullptr where there is none or it may not be opened.
  static std::unique_ptr<Lens> find(const std::vector<std::int64_t>& devices);
  ~Lens();
  Lens(const Lens&) = delete;
  Lens& operator=(const Lens&) = delete;

  int min() const { return min_; }
  int max() const { return max_; }
  bool move(int position);

 private:
  Lens(int fd, int min, int max) : fd_(fd), min_(min), max_(max) {}
  int fd_;
  int min_, max_;
};

// How sharp the middle of the picture is: the contrast between near pixels,
// for its brightness. Comparable between pictures of the same scene and size.
double sharpness(const Picture& pic);

// Finds the sharpest position from the sharpness of one frame after another.
// No threads and no clock of its own.
class FocusSearch {
 public:
  FocusSearch(int min, int max);

  // Searches from the next frame on.
  void start();
  // Ends a search: the lens is to go to the best position it has seen, or back
  // to where it was if it has seen none.
  std::optional<int> abandon();
  // Whether to search again by itself when the scene has changed.
  void set_continuous(bool on) { continuous_ = on; }

  bool searching() const { return state_ != State::Idle; }
  // Whether the next frame's sharpness is needed: every frame's in a search,
  // now and then in continuous focus.
  bool wants_frame();
  // The sharpness of that frame. A position the lens is to go to, if any.
  std::optional<int> frame(double sharpness);
  // Whether the last search found a peak.
  bool found() const { return found_; }
  // Where it was, and how much sharper than the worst position.
  int best() const { return best_; }
  // Each position tried and its sharpness, in order.
  const std::vector<std::pair<int, double>>& tried() const { return tried_; }
  double gain() const { return least_ > 0 ? best_sharpness_ / least_ : 0; }

 private:
  enum class State { Idle, Coarse, Fine };
  std::optional<int> go(int position);
  std::optional<int> settle();

  const int min_, max_;
  State state_ = State::Idle;
  bool begun_ = false;
  bool continuous_ = false;
  bool found_ = false;
  int position_;
  int before_ = 0;  // where the lens was when the search began
  int end_ = 0;     // the last position of this pass
  int step_ = 0;    // between the positions of this pass
  int skip_ = 0;    // frames until the lens is seen where it was sent
  int best_ = 0;
  double best_sharpness_ = 0;
  double least_ = 0;
  std::vector<std::pair<int, double>> tried_;
  // Continuous focus, between searches.
  int idle_ = 0;
  double reference_ = 0;
  double last_ = 0;
  int changed_ = 0;
};

// What Camera.Parameters' focus-mode asks for.
enum class FocusMode { Auto, Infinity, Continuous };

// Focuses a preview as android.hardware.Camera describes it. Its calls may
// come from the app's thread and the preview's at once.
class Focuser {
 public:
  // `move` sends the lens to a position between `min`, infinity, and `max`.
  Focuser(int min, int max, std::function<bool(int)> move);

  // `done`: an autofocus() has ended, in focus or not. `moving`: continuous
  // focus has begun (true) or ended a search. Both on the preview's thread,
  // and not once cancel() or end() has returned. They must not call back.
  void set_callbacks(std::function<void(bool)> done,
                     std::function<void(bool)> moving);
  void set_mode(FocusMode mode);
  // A preview starts, and has stopped.
  void begin();
  void end();

  // Camera.autoFocus: the answer where there is one already, else `done`
  // brings it. Continuous focus then holds still until cancel().
  std::optional<bool> autofocus();
  void cancel();

  bool wants_frame();
  void frame(double sharpness);

 private:
  void send(std::optional<int> position);
  void follow();

  const int min_;
  const std::function<bool(int)> move_;
  std::mutex mu_;
  std::function<void(bool)> done_;
  std::function<void(bool)> moving_;
  FocusSearch search_;
  FocusMode mode_ = FocusMode::Auto;
  bool running_ = false;
  bool asked_ = false;   // autofocus() waits for its answer
  bool locked_ = false;  // continuous focus holds still
  bool said_moving_ = false;
  int searched_ = 0;  // frames of this search
  int settle_ = 0;    // frames until the exposure has settled
};

}  // namespace acl::svc::camera

#endif  // ACL_SVC_CAMERA_FOCUS_H
