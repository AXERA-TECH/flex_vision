// Quaternion / Euler helpers, ported 1:1 from python_ref/DigiAcq_client.py.
//
// Kept free of OpenCV so the attitude path can be unit-tested without a GUI
// build (see tools/selftest.cpp).
#pragma once

#include <cmath>

namespace da {

struct Quat {
  double w = 1.0;
  double x = 0.0;
  double y = 0.0;
  double z = 0.0;
};

struct Euler {
  double roll = 0.0;
  double pitch = 0.0;
  double yaw = 0.0;
};

constexpr double kPi = 3.14159265358979323846;
constexpr double kDegPerRad = 180.0 / kPi;

// Board installation frame: a rotation about Z ONLY.
//
// The AHRS already works in a Z-up frame.  initializeFromAcc() builds its
// quaternion from sqrt(2(1+az)), and Mahony's predicted gravity is
// vz = q0^2 - q1^2 - q2^2 + q3^2, which is +1 for the identity quaternion, so a
// board lying flat with sensor Z pointing up reads zero on every angle.
//
// WHAT THIS ROTATION IS FOR, AND WHY IT CANNOT BE DONE WITH FLIP FLAGS.
//
// If the IMU is soldered with its X/Y turned 90 degrees relative to how the board
// is actually held, an operator tilting the board about its physical X sees the
// panel respond on Y, and vice versa.  That is an axis SWAP, and --imu-flip-axes
// cannot express it: negating angles only changes signs, it never exchanges two
// axes.  Swapping two axes in a right-handed frame is also not a rotation at all
// (its determinant is -1), so it has to be done as a rotation about the remaining
// axis - which is exactly what this mount is.
//
// It stays a rotation about Z so the vertical axis is untouched and the wireframe
// keeps Z up.  Only the angle changes.
//
// HISTORY - this used to be RotX(-90) (w=+s, x=-s), chosen to make "panel Y point
// to world up".  That was a workaround for a wireframe LABEL bug: the arrows were
// labelled {"Y","Z","X"} against axes 0/1/2, so the operator's sign reports did
// not match the maths.  RotX(-90) made a vertical spin drive pitch instead of yaw
// and left the real label defect in place through three rounds of sign-flipping.
// It was then set to identity, which was right for the labels but left the X/Y
// mounting offset uncorrected.
inline Quat mountQuatRotZ(double degZ) {
  const double half = 0.5 * degZ * kPi / 180.0;
  return Quat{std::cos(half), 0.0, 0.0, std::sin(half)};
}

// The installation offset in effect.  See --imu-mount-rot.
inline Quat mountQuat(double degZ) { return mountQuatRotZ(degZ); }

// ZYX (yaw-pitch-roll) Euler angles in degrees to a quaternion.
inline Quat eulerToQuat(double rollDeg, double pitchDeg, double yawDeg) {
  const double k = kPi / 180.0 * 0.5;
  const double hr = rollDeg * k;
  const double hp = pitchDeg * k;
  const double hy = yawDeg * k;
  const double cr = std::cos(hr), sr = std::sin(hr);
  const double cp = std::cos(hp), sp = std::sin(hp);
  const double cy = std::cos(hy), sy = std::sin(hy);
  return Quat{
      cr * cp * cy + sr * sp * sy,
      sr * cp * cy - cr * sp * sy,
      cr * sp * cy + sr * cp * sy,
      cr * cp * sy - sr * sp * cy,
  };
}

inline Quat quatMultiply(const Quat& a, const Quat& b) {
  return Quat{
      a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
      a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
      a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
      a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
  };
}

inline Quat quatConjugate(const Quat& q) { return Quat{q.w, -q.x, -q.y, -q.z}; }

inline double quatNorm(const Quat& q) {
  return std::sqrt(q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z);
}

inline Quat quatNormalized(const Quat& q) {
  const double n = quatNorm(q);
  if (n <= 0.0) return Quat{};
  return Quat{q.w / n, q.x / n, q.y / n, q.z / n};
}

inline Euler quatToEulerDeg(const Quat& q) {
  const double roll =
      std::atan2(2.0 * (q.w * q.x + q.y * q.z), 1.0 - 2.0 * (q.x * q.x + q.y * q.y));
  double pitchArg = 2.0 * (q.w * q.y - q.z * q.x);
  if (pitchArg > 1.0) pitchArg = 1.0;
  if (pitchArg < -1.0) pitchArg = -1.0;
  const double pitch = std::asin(pitchArg);
  const double yaw =
      std::atan2(2.0 * (q.w * q.z + q.x * q.y), 1.0 - 2.0 * (q.y * q.y + q.z * q.z));
  return Euler{roll * kDegPerRad, pitch * kDegPerRad, yaw * kDegPerRad};
}

// Re-express a sensor-frame quaternion in the display frame.
//
// `mountRotZDeg` is the installation offset from --imu-mount-rot.  A mechanical
// offset belongs HERE rather than in the flip flags, because it has to rotate the
// axes rather than negate angles - see the comment on mountQuatRotZ().
inline Quat applyMount(const Quat& q, double mountRotZDeg) {
  const Quat mount = mountQuat(mountRotZDeg);
  return quatMultiply(mount, quatMultiply(q, quatConjugate(mount)));
}

// Flip the sign of the requested display Euler angles and rebuild the quat.
//
// Correcting at the Euler level is what the user can reason about ("--flip x"
// must reverse roll).  Conjugating the quaternion instead exchanges roll and
// yaw, which left the other axes wrong.  The filter is never touched: negating
// a raw ACC/GYRO axis turns its frame left-handed and reverses Mahony's
// cross-product correction, producing the swing-then-creep artefact.
inline Quat mirrorQuat(const Quat& q, bool flipX, bool flipY, bool flipZ) {
  if (!flipX && !flipY && !flipZ) return q;
  Euler e = quatToEulerDeg(q);
  if (flipX) e.roll = -e.roll;
  if (flipY) e.pitch = -e.pitch;
  if (flipZ) e.yaw = -e.yaw;
  return eulerToQuat(e.roll, e.pitch, e.yaw);
}

}  // namespace da
