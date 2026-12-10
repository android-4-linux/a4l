// SPDX-License-Identifier: Apache-2.0
// Provenance: the constant-velocity Kalman filter of toyota-connected/
// ivi-homescreen's location service (shared/src/location/kalman_cv.cc,
// Apache-2.0), re-implemented over a4l's LocationFix: the same state, process
// noise, gate, restart and re-anchoring. The fix's accuracy radius is mapped to
// a variance here, and the accuracy reported is never better than the fix's
// own. No GPL-3.0 sources.
#include "svc/location/kalman_cv.h"

#include <cmath>
#include <cstdlib>
#include <ctime>
#include <mutex>
#include <string>
#include <utility>

namespace acl::svc::location {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kMetersPerDegLat = 111320.0;
// Variance of the unknown starting velocity, (m/s)^2.
constexpr double kInitVelVar = 50.0 * 50.0;
// A fix with no usable accuracy is taken as 10 m on each axis.
constexpr double kDefaultSigma = 10.0;
// Android's accuracy is the radius holding the position with 68% probability.
// For the same normal error on both axes that radius is 1.51 sigma.
constexpr double kRadius68PerSigma = 1.5096;
constexpr double kChi2Gate2Dof = 13.816;
constexpr int kMaxRejects = 3;
constexpr double kReanchorMeters = 10000.0;
// Below this speed the direction of travel is noise.
constexpr double kMinSpeedForBearing = 0.5;

double meters_per_deg_lon(double lat_deg) {
  // A divisor: kept above zero at the poles.
  const double scale = kMetersPerDegLat * std::cos(lat_deg * kPi / 180.0);
  return scale > 1.0 ? scale : 1.0;
}

double axis_variance(double accuracy_m) {
  const double sigma = (std::isfinite(accuracy_m) && accuracy_m > 0.0)
                           ? accuracy_m / kRadius68PerSigma
                           : kDefaultSigma;
  return sigma * sigma;
}

std::int64_t now_ms() {
  timespec ts{};
  ::clock_gettime(CLOCK_REALTIME, &ts);
  return static_cast<std::int64_t>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

}  // namespace

KalmanCv::Result KalmanCv::update(const LocationFix& in, LocationFix* out) {
  if (!std::isfinite(in.latitude) || !std::isfinite(in.longitude))
    return Result::kDropped;
  LocationFix fix = in;
  if (fix.timestamp_ms <= 0)
    fix.timestamp_ms = now_ms();
  const double var = axis_variance(fix.accuracy_m);

  if (!have_state_) {
    seed(fix, var, var);
    write(fix, out);
    return Result::kSeeded;
  }
  const std::int64_t d_ms = fix.timestamp_ms - last_ms_;
  if (d_ms < 0)
    return Result::kDropped;
  const double dt = static_cast<double>(d_ms) / 1000.0;

  const double e_meas =
      (fix.longitude - anchor_lon_) * meters_per_deg_lon(anchor_lat_);
  const double n_meas = (fix.latitude - anchor_lat_) * kMetersPerDegLat;

  // Predict to the fix's time.
  x_[0] += x_[2] * dt;
  x_[1] += x_[3] * dt;
  p_ = predicted_p(dt);
  last_ms_ = fix.timestamp_ms;

  // Innovation y and its covariance S = P[0..1][0..1] + R.
  const double y_e = e_meas - x_[0];
  const double y_n = n_meas - x_[1];
  const double s00 = p_[0][0] + var;
  const double s01 = p_[0][1];
  const double s10 = p_[1][0];
  const double s11 = p_[1][1] + var;
  const double det = s00 * s11 - s01 * s10;
  if (!(std::fabs(det) > 0.0)) {
    write(fix, out);
    return Result::kRejected;
  }
  const double si00 = s11 / det;
  const double si01 = -s01 / det;
  const double si10 = -s10 / det;
  const double si11 = s00 / det;
  const double nis =
      y_e * (si00 * y_e + si01 * y_n) + y_n * (si10 * y_e + si11 * y_n);
  if (!(nis <= kChi2Gate2Dof)) {
    if (++rejects_ >= kMaxRejects) {
      seed(fix, var, var);
      write(fix, out);
      return Result::kSeeded;
    }
    write(fix, out);
    return Result::kRejected;
  }
  rejects_ = 0;

  // K = P H^T S^-1; x += K y; P = (I - K H) P.
  std::array<std::array<double, 2>, 4> k{};
  for (std::size_t i = 0; i < 4; ++i) {
    k[i][0] = p_[i][0] * si00 + p_[i][1] * si10;
    k[i][1] = p_[i][0] * si01 + p_[i][1] * si11;
  }
  for (std::size_t i = 0; i < 4; ++i)
    x_[i] += k[i][0] * y_e + k[i][1] * y_n;
  Mat4 ikh{};
  for (std::size_t i = 0; i < 4; ++i) {
    ikh[i][i] = 1.0;
    ikh[i][0] -= k[i][0];
    ikh[i][1] -= k[i][1];
  }
  Mat4 np{};
  for (std::size_t i = 0; i < 4; ++i)
    for (std::size_t m = 0; m < 4; ++m)
      for (std::size_t j = 0; j < 4; ++j)
        np[i][j] += ikh[i][m] * p_[m][j];
  for (std::size_t i = 0; i < 4; ++i)
    for (std::size_t j = i; j < 4; ++j) {
      const double avg = 0.5 * (np[i][j] + np[j][i]);
      np[i][j] = avg;
      np[j][i] = avg;
    }
  p_ = np;
  reanchor_if_far();
  write(fix, out);
  return Result::kAccepted;
}

void KalmanCv::seed(const LocationFix& fix, double var_e, double var_n) {
  anchor_lat_ = fix.latitude;
  anchor_lon_ = fix.longitude;
  x_ = {0.0, 0.0, 0.0, 0.0};
  p_ = Mat4{};
  p_[0][0] = var_e;
  p_[1][1] = var_n;
  p_[2][2] = kInitVelVar;
  p_[3][3] = kInitVelVar;
  last_ms_ = fix.timestamp_ms;
  have_state_ = true;
  rejects_ = 0;
}

// F P F^T + Q(dt), with white-noise acceleration of density q on each axis.
KalmanCv::Mat4 KalmanCv::predicted_p(double dt) const {
  Mat4 fp = p_;  // F P: row i += dt * row i+2, for i = 0, 1
  for (std::size_t j = 0; j < 4; ++j) {
    fp[0][j] += dt * p_[2][j];
    fp[1][j] += dt * p_[3][j];
  }
  Mat4 out = fp;  // (F P) F^T: column j += dt * column j+2, for j = 0, 1
  for (std::size_t i = 0; i < 4; ++i) {
    out[i][0] += dt * fp[i][2];
    out[i][1] += dt * fp[i][3];
  }
  const double dt2 = dt * dt;
  const double dt3 = dt2 * dt;
  for (std::size_t a = 0; a < 2; ++a) {
    out[a][a] += q_ * dt3 / 3.0;
    out[a][a + 2] += q_ * dt2 / 2.0;
    out[a + 2][a] += q_ * dt2 / 2.0;
    out[a + 2][a + 2] += q_ * dt;
  }
  return out;
}

void KalmanCv::reanchor_if_far() {
  if (std::sqrt(x_[0] * x_[0] + x_[1] * x_[1]) <= kReanchorMeters)
    return;
  // The covariance is in metres and does not change; the east offset was
  // measured with the old anchor's scale.
  const double old_lat = anchor_lat_;
  anchor_lat_ += x_[1] / kMetersPerDegLat;
  anchor_lon_ += x_[0] / meters_per_deg_lon(old_lat);
  x_[0] = 0.0;
  x_[1] = 0.0;
}

void KalmanCv::write(const LocationFix& fix, LocationFix* out) const {
  if (out == nullptr)
    return;
  *out = fix;  // altitude and time
  out->latitude = anchor_lat_ + x_[1] / kMetersPerDegLat;
  out->longitude = anchor_lon_ + x_[0] / meters_per_deg_lon(anchor_lat_);
  const double var = 0.5 * (p_[0][0] + p_[1][1]);
  out->accuracy_m = kRadius68PerSigma * std::sqrt(var > 0.0 ? var : 0.0);
  // The covariance takes each fix's error as independent of the last. A
  // receiver's error drifts slowly instead (measured on the Pi 4's u-blox:
  // standing still, the filtered fixes spread as far as the raw ones while the
  // covariance claimed half the radius), so the radius reported is never
  // smaller than the fix's own.
  if (std::isfinite(fix.accuracy_m) && fix.accuracy_m > out->accuracy_m)
    out->accuracy_m = fix.accuracy_m;
  const double speed = std::sqrt(x_[2] * x_[2] + x_[3] * x_[3]);
  out->speed_mps = speed;
  out->has_speed = true;
  if (speed > kMinSpeedForBearing) {
    double course = std::atan2(x_[2], x_[3]) * 180.0 / kPi;  // from north
    if (course < 0.0)
      course += 360.0;
    out->bearing_deg = course;
    out->has_bearing = true;
  } else {
    out->bearing_deg = 0.0;
    out->has_bearing = false;
  }
}

bool parse_filter_spec(std::string_view spec, double* q) {
  constexpr std::string_view kName = "kalman.cv";
  if (spec.substr(0, kName.size()) != kName)
    return false;
  std::string_view rest = spec.substr(kName.size());
  *q = KalmanCv::kDefaultQ;
  if (rest.empty())
    return true;
  if (rest.substr(0, 3) != "?q=")
    return false;
  const std::string v(rest.substr(3));
  char* end = nullptr;
  const double d = std::strtod(v.c_str(), &end);
  if (end != v.c_str() && *end == '\0' && std::isfinite(d) && d > 0.0)
    *q = d;
  return true;
}

namespace {

class FilteredSource final : public LocationSource {
 public:
  FilteredSource(std::unique_ptr<LocationSource> inner, double q)
      : inner_(std::move(inner)), q_(q) {}
  ~FilteredSource() override { stop(); }

  const char* name() const override { return inner_->name(); }
  void set_satellite_sink(SatelliteSink sink) override {
    inner_->set_satellite_sink(std::move(sink));
  }
  void set_nmea_sink(NmeaSink sink) override {
    inner_->set_nmea_sink(std::move(sink));
  }
  void set_nmea_wanted(bool wanted) override {
    inner_->set_nmea_wanted(wanted);
  }
  bool start(LocationSink sink) override {
    {
      const std::lock_guard<std::mutex> lk(m_);
      filter_ = KalmanCv(q_);  // a restart starts the filter afresh
    }
    return inner_->start([this, sink = std::move(sink)](const LocationFix& f) {
      LocationFix out;
      KalmanCv::Result r;
      {
        // A source may deliver from more than one thread (auto has two).
        const std::lock_guard<std::mutex> lk(m_);
        r = filter_.update(f, &out);
      }
      if (r != KalmanCv::Result::kDropped && sink)
        sink(out);
    });
  }
  void stop() override { inner_->stop(); }

 private:
  std::unique_ptr<LocationSource> inner_;
  double q_;
  std::mutex m_;
  KalmanCv filter_;
};

}  // namespace

std::unique_ptr<LocationSource> make_filtered_source(
    std::unique_ptr<LocationSource> inner,
    double q) {
  return std::make_unique<FilteredSource>(std::move(inner), q);
}

}  // namespace acl::svc::location
