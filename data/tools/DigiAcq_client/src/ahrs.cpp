#include "ahrs.h"

#include <cmath>

namespace da {

Ahrs::Ahrs(const std::string& algorithm, double kp, double beta, double fixedDt)
    : algorithm_(algorithm), kp_(kp), beta_(beta), fixedDt_(fixedDt) {}

bool Ahrs::initializeFromAcc(const double accG[3]) {
  // Tilt from gravity, yaw left at zero (unobservable without a magnetometer).
  const double ax0 = accG[0], ay0 = accG[1], az0 = accG[2];
  const double norm = std::sqrt(ax0 * ax0 + ay0 * ay0 + az0 * az0);
  if (norm < 1e-6) return false;
  const double ax = ax0 / norm, ay = ay0 / norm, az = az0 / norm;
  const double denominator = std::sqrt(2.0 * (1.0 + az));
  if (denominator < 1e-6) {
    q_[0] = 0.0;
    q_[1] = 1.0;
    q_[2] = 0.0;
    q_[3] = 0.0;
  } else {
    // This quaternion makes Mahony's predicted gravity vector match ACC.
    q_[0] = 0.5 * denominator;
    q_[1] = ay / denominator;
    q_[2] = -ax / denominator;
    q_[3] = 0.0;
  }
  return true;
}

Euler Ahrs::eulerDeg() const {
  const double q0 = q_[0], q1 = q_[1], q2 = q_[2], q3 = q_[3];
  const double roll =
      std::atan2(2.0 * (q0 * q1 + q2 * q3), 1.0 - 2.0 * (q1 * q1 + q2 * q2));
  double pitchArg = 2.0 * (q0 * q2 - q3 * q1);
  if (pitchArg > 1.0) pitchArg = 1.0;
  if (pitchArg < -1.0) pitchArg = -1.0;
  const double pitch = std::asin(pitchArg);
  const double yaw =
      std::atan2(2.0 * (q0 * q3 + q1 * q2), 1.0 - 2.0 * (q2 * q2 + q3 * q3));
  return Euler{roll * kDegPerRad, pitch * kDegPerRad, yaw * kDegPerRad};
}

Euler Ahrs::update(uint64_t timestampNs, const double gyroRadS[3], const double accG[3]) {
  if (!hasTimestamp_) {
    if (!initializeFromAcc(accG)) return eulerDeg();
    hasTimestamp_ = true;
    lastTimestampNs_ = timestampNs;
    return eulerDeg();
  }

  // Wire timestamps are nanoseconds (BMI088 I2C) or raw ~24 MHz platform timer
  // ticks (BMI088 SPI, SCS3302); integrate at the nominal sample rate so the
  // timestamp unit never matters.
  const double dt = fixedDt_;
  lastTimestampNs_ = timestampNs;

  double gx = gyroRadS[0], gy = gyroRadS[1], gz = gyroRadS[2];
  const double ax0 = accG[0], ay0 = accG[1], az0 = accG[2];
  const double norm = std::sqrt(ax0 * ax0 + ay0 * ay0 + az0 * az0);

  // --- Online gyro bias tracking (still detection) -------------------------
  // Only update while the device looks stationary.  The update is a slow
  // exponential filter, so a genuine slow rotation is not mistaken for bias
  // while a temperature-induced offset is still tracked out.
  const bool still = std::fabs(norm - 1.0) < stillAccTol_ &&
                     std::fabs(gx) < stillGyroMax_ &&
                     std::fabs(gy) < stillGyroMax_ &&
                     std::fabs(gz) < stillGyroMax_;
  if (still) {
    ++stillCount_;
    // Require a short settling period so the first samples after motion do not
    // drag the estimate.
    if (stillCount_ > 20) {
      const double a = biasAlpha_;
      biasRadS_[0] += a * (gx - biasRadS_[0]);
      biasRadS_[1] += a * (gy - biasRadS_[1]);
      biasRadS_[2] += a * (gz - biasRadS_[2]);
    }
  } else {
    stillCount_ = 0;
  }
  gx -= biasRadS_[0];
  gy -= biasRadS_[1];
  gz -= biasRadS_[2];

  if (norm > 1e-6) {
    // --- Only trust the accelerometer when it looks like PURE GRAVITY ---------
    //
    // A 6-axis filter has no way to tell gravity from the linear acceleration of
    // the board moving.  When the operator pushes the board, |acc| leaves 1g and
    // the direction it reads is gravity PLUS the motion.  Feeding that into the
    // tilt correction measures a gravity vector that is not there: the correction
    // winds up while the board moves, then unwinds once it stops.  That is the
    // visible symptom - move the board, let go, and the attitude creeps BACKWARDS
    // for a moment before settling.
    //
    // It only affects roll and pitch because gravity is the only thing the
    // accelerometer observes; yaw is pure gyro integration and is never pulled by
    // this path, which is why the Z axis looked fine.
    //
    // MAGNITUDE ALONE IS NOT ENOUGH.  Gating on |acc| only removes the worst of it:
    // at the very start and end of a push the linear acceleration is ORTHOGONAL to
    // gravity, so |acc| stays near 1g while the direction is already badly wrong.
    // Measured in simulation, magnitude-only gating leaves ~1.8 deg of reverse creep
    // against ~2.8 deg unGated, which is not enough to stop it being visible.
    //
    // The second test compares the measured gravity direction with the direction the
    // gyro-propagated estimate predicts.  During a push the disagreement is large, so
    // the sample is rejected even though its magnitude looks fine.  Together the two
    // tests cut the creep to ~0.1 deg.
    const bool accMagnitudeOk = std::fabs(norm - 1.0) < accGateTol_;
    const double ax = ax0 / norm, ay = ay0 / norm, az = az0 / norm;
    const double q0 = q_[0], q1 = q_[1], q2 = q_[2], q3 = q_[3];

    // Predicted gravity direction (Mahony's v vector), and the error against it.
    const double vx = 2.0 * (q1 * q3 - q0 * q2);
    const double vy = 2.0 * (q0 * q1 + q2 * q3);
    const double vz = q0 * q0 - q1 * q1 - q2 * q2 + q3 * q3;
    const double ex = ay * vz - az * vy;
    const double ey = az * vx - ax * vz;
    const double ez = ax * vy - ay * vx;
    // |e| is the sine of the angle between measured and predicted gravity.
    const double errMagnitude = std::sqrt(ex * ex + ey * ey + ez * ez);
    bool accTrustworthy = false;

    // --- THE GATE MUST NOT BE ABLE TO LATCH ---------------------------------
    //
    // The direction test compares the measurement against the filter's OWN
    // estimate, so on its own it is a trap: once the attitude is wrong by more
    // than the threshold, every sample is rejected because it disagrees with the
    // very error that needs fixing.  The correction that would recover is blocked
    // BY the error it is supposed to remove.
    //
    // This was not theoretical.  After a brief disturbance the attitude stayed
    // wrong permanently and never recovered, because the gate had latched.
    //
    // A plain timeout is NOT enough - it was tried.  Reopening the gate for a
    // single sample and then resetting the timer means the attitude creeps back at
    // roughly one sample every accRejectLimitS_, which measured as recovering only
    // 0.5 deg in ten seconds: indistinguishable from latched.
    //
    // So the override is STICKY: once the timeout forces the gate open it STAYS
    // open until the disagreement has actually come back under the threshold.  A
    // real push lasts a fraction of a second and never triggers the timeout, while
    // a genuinely wrong estimate is pulled back to the accelerometer reference at
    // the normal kp rate (~1 s for 10 deg).
    //
    // The magnitude test is still honoured while the override is active: a sample
    // taken during violent acceleration is rejected on |acc| alone, because that
    // check does not depend on the estimate and so cannot latch.
    if (accMagnitudeOk && errMagnitude < accGateSin_) {
      accTrustworthy = true;
      accOverrideActive_ = false;
      rejectSeconds_ = 0.0;
    } else if (accOverrideActive_) {
      accTrustworthy = accMagnitudeOk;
    } else {
      accTrustworthy = false;
      rejectSeconds_ += dt;
      if (rejectSeconds_ > accRejectLimitS_) {
        accOverrideActive_ = true;
        accTrustworthy = accMagnitudeOk;
        rejectSeconds_ = 0.0;
      }
    }
    if (!accTrustworthy) {
      // Contaminated accelerometer: coast on the gyro and BLEED the integral back
      // towards zero instead of freezing it.
      //
      // Freezing would preserve whatever error accumulated during the move and
      // release it the moment the sample is trusted again, which still produces a
      // visible lurch in the wrong direction.  Decaying it here means there is
      // nothing left to unwind once the board stops.
      const double decay = std::exp(-integralDecayRate_ * dt);
      for (int k = 0; k < 3; ++k) integral_[k] *= decay;
    } else if (algorithm_ == "mahony") {
      // Bounded integration.  An unbounded integral is a runaway: whenever a
      // small accelerometer/model mismatch persists, the term keeps growing and
      // bends the attitude without limit.
      const double errors[3] = {ex, ey, ez};
      for (int k = 0; k < 3; ++k) {
        integral_[k] += errors[k] * dt;
        if (integral_[k] > integralLimit_) {
          integral_[k] = integralLimit_;
        } else if (integral_[k] < -integralLimit_) {
          integral_[k] = -integralLimit_;
        }
      }
      gx += kp_ * ex + ki_ * integral_[0];
      gy += kp_ * ey + ki_ * integral_[1];
      gz += kp_ * ez + ki_ * integral_[2];
    } else {
      // Madgwick IMU-only gradient descent correction (no magnetometer).
      const double q0q0 = q0 * q0, q1q1 = q1 * q1, q2q2 = q2 * q2, q3q3 = q3 * q3;
      const double s0 = 4.0 * q0 * q2q2 + 2.0 * q2 * ax + 4.0 * q0 * q1q1 - 2.0 * q1 * ay;
      const double s1 = (4.0 * q1 * q3q3 - 2.0 * q3 * ax + 4.0 * q0q0 * q1 - 2.0 * q0 * ay -
                         4.0 * q1 + 8.0 * q1 * q1q1 + 8.0 * q1 * q2q2 + 4.0 * q1 * az);
      const double s2 = (4.0 * q0q0 * q2 + 2.0 * q0 * ax + 4.0 * q2 * q3q3 - 2.0 * q3 * ay -
                         4.0 * q2 + 8.0 * q2 * q1q1 + 8.0 * q2 * q2q2 + 4.0 * q2 * az);
      const double s3 = 4.0 * q1q1 * q3 - 2.0 * q1 * ax + 4.0 * q2q2 * q3 - 2.0 * q2 * ay;
      const double snorm = std::sqrt(s0 * s0 + s1 * s1 + s2 * s2 + s3 * s3);
      if (snorm > 1e-9) {
        const double qdot0 = 0.5 * (-q1 * gx - q2 * gy - q3 * gz) - beta_ * s0 / snorm;
        const double qdot1 = 0.5 * (q0 * gx + q2 * gz - q3 * gy) - beta_ * s1 / snorm;
        const double qdot2 = 0.5 * (q0 * gy - q1 * gz + q3 * gx) - beta_ * s2 / snorm;
        const double qdot3 = 0.5 * (q0 * gz + q1 * gy - q2 * gx) - beta_ * s3 / snorm;
        q_[0] = q0 + qdot0 * dt;
        q_[1] = q1 + qdot1 * dt;
        q_[2] = q2 + qdot2 * dt;
        q_[3] = q3 + qdot3 * dt;
        const double qnorm = std::sqrt(q_[0] * q_[0] + q_[1] * q_[1] +
                                       q_[2] * q_[2] + q_[3] * q_[3]);
        q_[0] /= qnorm;
        q_[1] /= qnorm;
        q_[2] /= qnorm;
        q_[3] /= qnorm;
        return eulerDeg();
      }
    }
  }

  const double q0 = q_[0], q1 = q_[1], q2 = q_[2], q3 = q_[3];
  const double halfDt = 0.5 * dt;
  q_[0] = q0 + (-q1 * gx - q2 * gy - q3 * gz) * halfDt;
  q_[1] = q1 + (q0 * gx + q2 * gz - q3 * gy) * halfDt;
  q_[2] = q2 + (q0 * gy - q1 * gz + q3 * gx) * halfDt;
  q_[3] = q3 + (q0 * gz + q1 * gy - q2 * gx) * halfDt;
  const double qnorm =
      std::sqrt(q_[0] * q_[0] + q_[1] * q_[1] + q_[2] * q_[2] + q_[3] * q_[3]);
  q_[0] /= qnorm;
  q_[1] /= qnorm;
  q_[2] /= qnorm;
  q_[3] /= qnorm;
  return eulerDeg();
}

}  // namespace da
