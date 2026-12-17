// 6-axis Mahony / Madgwick AHRS, ported 1:1 from Ahrs in
// python_ref/imu_acm_receiver.py.
//
// The online gyro-bias learner is deliberately preserved: BMI088 drifts with
// temperature, and a 0.5 deg/s residual becomes 30 degrees after one minute.
// Still detection is |acc| within 8% of 1g AND all three gyro axes below
// 3 deg/s.
#pragma once

#include <cstdint>
#include <string>

#include "quat.h"

namespace da {

class Ahrs {
 public:
  Ahrs(const std::string& algorithm, double kp, double beta, double fixedDt);

  // `gyroRadS` is in rad/s, `accG` in g.  Returns the fused Euler angles in
  // degrees (all zero before the first sample initialises the tilt).
  Euler update(uint64_t timestampNs, const double gyroRadS[3], const double accG[3]);

  Euler eulerDeg() const;
  Quat quaternion() const { return Quat{q_[0], q_[1], q_[2], q_[3]}; }
  const std::string& algorithm() const { return algorithm_; }

 private:
  bool initializeFromAcc(const double accG[3]);

  std::string algorithm_;
  double kp_ = 1.0;
  double beta_ = 0.08;
  double fixedDt_ = 0.01;
  double q_[4] = {1.0, 0.0, 0.0, 0.0};
  double integral_[3] = {0.0, 0.0, 0.0};
  bool hasTimestamp_ = false;
  uint64_t lastTimestampNs_ = 0;
  double biasRadS_[3] = {0.0, 0.0, 0.0};
  int stillCount_ = 0;
  double biasAlpha_ = 0.002;   // per-sample filter weight while still
  double stillGyroMax_ = 0.05; // rad/s (~3 deg/s): must be "not moving"
  double stillAccTol_ = 0.08;  // g: |acc| must stay within +-8% of 1g
  // How far |acc| may stray from 1g before the accelerometer is treated as
  // contaminated by linear acceleration and ignored for tilt correction.
  //
  // A 6-axis filter cannot separate gravity from the board being pushed, so when
  // |acc| leaves this band the measured "gravity" direction is wrong.  Correcting
  // against it winds up the Mahony integral while the board moves, and the integral
  // then unwinds after it stops - which is exactly the visible "moves the wrong way
  // for a moment after you stop" artefact.  It affects roll and pitch only, because
  // gravity is the only observation available and yaw is pure gyro integration.
  //
  // Wider than stillAccTol_ on purpose: still detection wants a tight band to learn
  // the gyro bias, while tilt correction only needs to reject real motion.
  double accGateTol_ = 0.10;  // g: ignore acc for tilt when |acc| is off 1g by more
  // Second gate: reject the sample when the measured gravity direction disagrees
  // with the gyro-propagated estimate by more than this (sine of the angle).
  //
  // Magnitude gating alone is not sufficient.  At the start and end of a push the
  // linear acceleration is orthogonal to gravity, so |acc| stays near 1g while the
  // direction is already wrong.  Measured in simulation, with a 0.25 g push on a
  // board tilted 20 deg, the reverse creep after release is:
  //
  //     no gate                2.76 deg
  //     magnitude only         1.84 deg
  //     magnitude + sin 0.087  0.39 deg
  //     magnitude + sin 0.050  0.13 deg   <- used here
  //     magnitude + sin 0.030  0.05 deg
  //
  // 0.05 (about 2.9 deg of disagreement) is the balance: it removes the creep while
  // still accepting a genuine slow tilt, where the gyro and accelerometer agree
  // closely because the board really is rotating.
  double accGateSin_ = 0.05;
  // HARD TIME LIMIT on the gate, in seconds.
  //
  // The direction test compares the measurement against the filter's own estimate,
  // which makes it self-referential: an attitude that is already wrong produces a
  // large disagreement, so the gate rejects precisely the samples that would fix
  // it.  Without an escape the filter latches - the attitude stays wrong forever
  // after any disturbance, which is exactly what happened in the field after a
  // depth-stream dropout.
  //
  // The escape must be STICKY, not a per-sample override.  Reopening for one sample
  // and resetting the timer recovers about 0.5 deg per ten seconds, which is
  // indistinguishable from latched; that variant was tried and it failed.  Once
  // this limit trips, the gate stays open until the disagreement actually falls
  // back under accGateSin_.
  //
  // 0.5 s is longer than a real push (typically 0.1-0.4 s) so normal motion is
  // still rejected, and short enough that recovery is prompt.
  double accRejectLimitS_ = 0.5;
  // Seconds the accelerometer has been continuously rejected (drives the limit).
  double rejectSeconds_ = 0.0;
  // True while the timeout override is holding the gate open.
  bool accOverrideActive_ = false;
  // How fast the tilt-correction integral bleeds off while the accelerometer is
  // being ignored, in 1/s.  3.0 gives a ~0.33 s time constant: slow enough not to
  // disturb normal operation, fast enough that a second of motion leaves nothing
  // to unwind when the board stops.
  double integralDecayRate_ = 3.0;
  double ki_ = 0.002;          // integral gain
  double integralLimit_ = 0.15;  // rad/s: bound on the integral correction
};

}  // namespace da
