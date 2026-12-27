// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l tests. No GPL-3.0 sources.
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <optional>
#include <utility>
#include <vector>

#include "svc/camera/focus.h"

using acl::svc::camera::Focuser;
using acl::svc::camera::FocusMode;
using acl::svc::camera::FocusSearch;
using acl::svc::camera::Picture;
using acl::svc::camera::sharpness;

namespace {

// A camera before a scene that is sharpest with the lens at `peak`, whose
// frames show the lens where it was two frames ago.
struct Scene {
  double peak;
  double contrast = 1;
  std::deque<int> lens{0, 0, 0};
  int moves = 0;

  double see() const {
    const double d = (lens.front() - peak) / 120.0;
    return contrast * (0.02 + std::exp(-d * d));
  }
  void next(std::optional<int> to) {
    lens.push_back(to.value_or(lens.back()));
    lens.pop_front();
    moves += to ? 1 : 0;
  }
};

int run(FocusSearch* f, Scene* s, int most) {
  int n = 0;
  for (; n < most && f->searching(); ++n)
    s->next(f->wants_frame() ? f->frame(s->see()) : std::nullopt);
  return n;
}

}  // namespace

TEST_CASE("camera: the search finds the sharpest position", "[camera]") {
  for (const int peak : {0, 90, 333, 512, 800, 1023}) {
    FocusSearch f(0, 1023);
    Scene s{static_cast<double>(peak)};
    f.start();
    const int frames = run(&f, &s, 200);
    INFO("peak " << peak << " in " << frames << " frames, at "
                 << s.lens.back());
    CHECK_FALSE(f.searching());
    CHECK(f.found());
    CHECK(std::abs(s.lens.back() - peak) <= 40);
    CHECK(frames <= 55);
  }
}

TEST_CASE("camera: a search cut short leaves the lens in focus", "[camera]") {
  // A photo taken as continuous focus begins: none of the search's frames, or
  // too few to have seen the lens anywhere.
  for (const int frames : {0, 1, 2, 3}) {
    FocusSearch f(0, 1023);
    Scene s{333};
    f.start();
    run(&f, &s, 200);
    const int focused = s.lens.back();
    REQUIRE(std::abs(focused - 333) <= 40);
    f.start();
    run(&f, &s, frames);
    s.next(f.abandon());
    INFO("after " << frames << " frames");
    CHECK(s.lens.back() == focused);
    CHECK_FALSE(f.searching());
  }
}

TEST_CASE("camera: a scene without contrast has no focus", "[camera]") {
  FocusSearch f(0, 1023);
  f.start();
  int n = 0;
  for (; n < 200 && f.searching(); ++n)
    f.frame(0.5);
  CHECK_FALSE(f.searching());
  CHECK_FALSE(f.found());
}

TEST_CASE("camera: continuous focus follows the scene", "[camera]") {
  FocusSearch f(0, 1023);
  Scene s{300};
  f.start();
  run(&f, &s, 200);
  const int settled = s.moves;
  const auto watch = [&](int frames) {
    for (int i = 0; i < frames; ++i)
      s.next(f.wants_frame() ? f.frame(s.see()) : std::nullopt);
  };
  f.set_continuous(true);
  watch(300);
  CHECK(s.moves == settled);  // nothing changed

  s.peak = 700;
  watch(200);
  CHECK_FALSE(f.searching());
  CHECK(std::abs(s.lens.back() - 700) <= 40);

  f.set_continuous(false);
  s.peak = 100;
  watch(200);
  CHECK(std::abs(s.lens.back() - 700) <= 40);
}

TEST_CASE("camera: a sharp picture is sharper, dark or bright", "[camera]") {
  constexpr unsigned kW = 96, kH = 48;
  const auto bars = [](int low, int high, int blur) {
    std::vector<std::uint8_t> y(kW * kH);
    for (unsigned r = 0; r < kH; ++r)
      for (unsigned x = 0; x < kW; ++x) {
        int sum = 0;
        for (int b = -blur; b <= blur; ++b)
          sum += ((static_cast<int>(x) + b + 64) / 8) % 2 != 0 ? high : low;
        y[r * kW + x] = static_cast<std::uint8_t>(sum / (2 * blur + 1));
      }
    return y;
  };
  const auto of = [](const std::vector<std::uint8_t>& y) {
    Picture p;
    p.width = kW;
    p.height = kH;
    p.y = p.uv = y.data();
    p.y_stride = kW;
    return sharpness(p);
  };
  const double sharp = of(bars(40, 200, 0));
  CHECK(sharp > 1.5 * of(bars(40, 200, 3)));
  CHECK(std::abs(of(bars(20, 100, 0)) - sharp) < 0.1 * sharp);
  CHECK(of(bars(90, 90, 0)) == 0);
}

namespace {

// A preview of a Scene, focused as an app asks.
struct Rig {
  Scene s{500};
  std::optional<int> to;
  std::vector<bool> done;
  std::vector<bool> moving;
  Focuser f{0, 1023, [this](int at) {
              to = at;
              return true;
            }};
  Rig() {
    f.set_callbacks([this](bool ok) { done.push_back(ok); },
                    [this](bool on) { moving.push_back(on); });
  }
  void watch(int frames) {
    for (int i = 0; i < frames; ++i) {
      if (f.wants_frame())
        f.frame(s.see());
      s.next(std::exchange(to, std::nullopt));
    }
  }
  int lens() const { return s.lens.back(); }
};

}  // namespace

TEST_CASE("camera: autoFocus answers once, when in focus", "[camera]") {
  Rig r;
  CHECK(r.f.autofocus() == true);  // no preview: nothing to wait for
  r.f.begin();
  r.watch(100);
  CHECK(r.s.moves == 0);  // not before it is asked for
  CHECK_FALSE(r.f.autofocus().has_value());
  r.watch(100);
  CHECK(r.done == std::vector<bool>{true});
  CHECK(std::abs(r.lens() - 500) <= 40);

  // Not after it has been cancelled.
  CHECK_FALSE(r.f.autofocus().has_value());
  r.watch(5);
  r.f.cancel();
  r.watch(100);
  CHECK(r.done.size() == 1);
}

TEST_CASE("camera: a preview that stops leaves the best focus", "[camera]") {
  Rig r;
  r.f.begin();
  CHECK_FALSE(r.f.autofocus().has_value());
  int frames = 0;
  while (r.lens() < 600 && ++frames < 100)
    r.watch(1);
  REQUIRE(r.lens() >= 600);
  r.f.end();
  REQUIRE(r.to.has_value());
  CHECK(std::abs(*r.to - 500) <= 120);
  CHECK(r.done.empty());
}

TEST_CASE("camera: continuous focus, held by autoFocus", "[camera]") {
  Rig r;
  r.f.set_mode(FocusMode::Continuous);
  r.f.begin();
  r.watch(100);
  CHECK(std::abs(r.lens() - 500) <= 40);
  CHECK(r.moving == std::vector<bool>{true, false});
  CHECK(r.f.autofocus() == true);
  r.s.peak = 200;
  r.watch(200);
  CHECK(std::abs(r.lens() - 500) <= 40);  // held
  r.f.cancel();
  r.s.peak = 800;
  r.watch(200);
  CHECK(std::abs(r.lens() - 800) <= 40);

  r.f.set_mode(FocusMode::Infinity);
  r.watch(3);
  CHECK(r.lens() == 0);
  CHECK(r.f.autofocus() == true);
}
