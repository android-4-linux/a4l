// SPDX-License-Identifier: Apache-2.0
// Provenance: the constant-velocity Kalman filter of toyota-connected/
// ivi-homescreen's location service (shared/src/location/kalman_cv.{hpp,cc},
// Apache-2.0), re-implemented over a4l's LocationFix. No GPL-3.0 sources.
#ifndef ACL_SVC_LOCATION_KALMAN_CV_H
#define ACL_SVC_LOCATION_KALMAN_CV_H

#include <array>
#include <cstdint>
#include <memory>
#include <string_view>

#include "svc/location/location.h"

namespace acl::svc::location {

// A constant-velocity Kalman filter over position fixes ("kalman.cv").
//
// The state is east, north and their velocities, in metres on a plane that
// touches the earth at the first fix, so the filter is linear. Each fix is a
// position measurement at its own timestamp; between fixes the position moves
// with the velocity, and q (m^2/s^3) says how much the velocity may change.
// A fix whose innovation fails a chi-square test (2 degrees of freedom,
// p = 0.001) is an outlier and corrects nothing; three in a row restart the
// filter at the newest. The plane is moved once the state is 10 km from it.
class KalmanCv {
 public:
  explicit KalmanCv(double q = kDefaultQ) : q_(q) {}

  static constexpr double kDefaultQ = 1.0;

  enum class Result {
    kSeeded,    // the first fix, or a restart: out is that fix
    kAccepted,  // out is the corrected estimate
    kRejected,  // an outlier: out is the estimate moved on to its time
    kDropped,   // older than the last fix: out is not written
  };

  // Takes one fix and writes the estimate at its time to `out`. The fix's
  // altitude goes through as it is; speed and bearing come from the state.
  Result update(const LocationFix& fix, LocationFix* out);

 private:
  using Mat4 = std::array<std::array<double, 4>, 4>;

  void seed(const LocationFix& fix, double var_e, double var_n);
  Mat4 predicted_p(double dt) const;
  void reanchor_if_far();
  void write(const LocationFix& fix, LocationFix* out) const;

  double q_;
  std::array<double, 4> x_{};  // e, n, v_e, v_n
  Mat4 p_{};
  double anchor_lat_ = 0.0;
  double anchor_lon_ = 0.0;
  std::int64_t last_ms_ = 0;
  bool have_state_ = false;
  int rejects_ = 0;
};

// ACL_LOCATION_FILTER: "kalman.cv" or "kalman.cv?q=<value>". Returns false for
// anything else. A missing, non-numeric or non-positive q is the default.
bool parse_filter_spec(std::string_view spec, double* q);

// `inner`, with each of its fixes put through a KalmanCv. A dropped fix
// (older than the last) is not delivered. Satellites go through as they are.
std::unique_ptr<LocationSource> make_filtered_source(
    std::unique_ptr<LocationSource> inner,
    double q);

}  // namespace acl::svc::location

#endif  // ACL_SVC_LOCATION_KALMAN_CV_H
