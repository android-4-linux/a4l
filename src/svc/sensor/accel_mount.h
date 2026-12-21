// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l design (Linux IIO ABI documentation for the
// mount_matrix attribute; Android SDK documentation for SensorEvent's
// coordinate system). No GPL-3.0 sources.
//
// An IIO accelerometer's reading as the one Android gives an app.
//
// The chip's axes are the chip's: how it is soldered to the board is told by
// its mount matrix, which turns a reading to the device's axes (x to the
// right of the screen, y to its top, z out of it). The sign is then the
// other way round from Android's. Linux reports the pull of gravity, so a
// device lying screen up reads -g on z; Android reports what the device
// rests against, +g. Measured on a PinePhone Pro (mpu6500, matrix
// "1, 0, 0; 0, -1, 0; 0, 0, 1"): raw z -10.2 m/s² screen up, raw y +9.9
// held upright, raw x -9.9 with its top to the left. Handed to an app
// unchanged, a game that picks its landscape side from the reading picked
// the wrong one.
#ifndef ACL_SVC_SENSOR_ACCEL_MOUNT_H
#define ACL_SVC_SENSOR_ACCEL_MOUNT_H

#include <cstdlib>
#include <string>

namespace acl::svc {

struct MountMatrix {
  float m[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
};

// Reads "1, 0, 0; 0, -1, 0; 0, 0, 1", as the kernel writes it. False, and
// `out` left as it was, unless there are nine numbers and the matrix turns
// no axis to nothing (a row of zeros is what an unset one reads as on some
// kernels).
inline bool parse_mount_matrix(const std::string& text, MountMatrix* out) {
  MountMatrix r;
  const char* p = text.c_str();
  for (float& v : r.m) {
    while (*p == ' ' || *p == ',' || *p == ';' || *p == '\t' || *p == '\n')
      ++p;
    char* end = nullptr;
    v = std::strtof(p, &end);
    if (end == p)
      return false;
    p = end;
  }
  for (int row = 0; row < 3; ++row) {
    if (r.m[row * 3] == 0 && r.m[row * 3 + 1] == 0 && r.m[row * 3 + 2] == 0)
      return false;
  }
  *out = r;
  return true;
}

// A reading in the chip's axes (m/s²) as Android's SensorEvent.values.
inline void iio_accel_to_android(const MountMatrix& mm,
                                 const float in[3],
                                 float out[3]) {
  for (int row = 0; row < 3; ++row) {
    out[row] = -(mm.m[row * 3] * in[0] + mm.m[row * 3 + 1] * in[1] +
                 mm.m[row * 3 + 2] * in[2]);
  }
}

}  // namespace acl::svc

#endif  // ACL_SVC_SENSOR_ACCEL_MOUNT_H
