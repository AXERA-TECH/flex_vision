// IMU raw timestamp -> video PTS domain conversion.
//
// THE BOARD REPORTS MICROSECONDS ON ALL THREE STREAMS (colour, depth, IMU).
// So this is now a 1:1 pass-through by default: scaleUs() returns 1.0 and no unit
// conversion happens anywhere on the host.  The colour, depth and IMU stamps are
// all already in the same microsecond domain and are compared directly.
//
// What remains here is NOT a unit conversion.  The automatic calibration measures
//
//     (host elapsed microseconds) / (board timestamp delta)
//
// which comes out at exactly 1.0000 for a board whose clock is perfect, and
// deviates only when the two crystals differ in RATE.  That ratio is a clock-rate
// correction, not a unit guess, and it is kept because no two crystals run at
// precisely the same speed - a 1% rate error is 36 ms of skew per hour, far more
// than the half-frame (16.7 ms) pairing window.
//
// HISTORY - the old behaviour is worth knowing before changing this again.  The
// driver's unit was previously unknown, so the code guessed: milliseconds for
// some devices, platform ticks for others, and it auto-calibrated because the
// guess was wrong on this hardware (the Python port assumed nanoseconds while the
// board reported microseconds, which made every IMU PTS 1000x too small and broke
// every colour/IMU match).  With the board unified on microseconds there is
// nothing left to guess.
//
// A positive --imu-ts-scale still overrides everything and disables calibration,
// which is the escape hatch if a future board reverts to another unit.
#pragma once

#include <cstdint>
#include <string>

namespace da {

struct ImuTimestampConfig {
  std::string device = "bmi088";
  std::string bus = "i2c";
  double scale = 0.0;
  double offsetUs = 0.0;

  // Set once the scale has been measured from the raw stream.  `autoScale` is
  // the value the calibration produced, reported so the console can print it.
  bool scaleMeasured = false;
  double autoScale = 0.0;

  // 0 -> device default; used by the caller to decide whether to derive it.
  double scaleUs() const;
  double toUs(uint64_t rawTimestamp) const;
  std::string describe() const;

  // True when --imu-ts-scale was given explicitly, which disables calibration.
  bool hasExplicitScale() const { return scale > 0.0; }

  // Applies a measured scale (microseconds per raw unit).
  void applyMeasuredScale(double measuredScale);
};

// Measures a plausible scale from two observations of the same stream:
// how many raw units elapsed between two samples, and how many microseconds of
// real time did.  Returns 0 when the input cannot support a conclusion.
//
// `rawSpan` must be positive.  The result is sanity-checked against the expected
// sample rate, so a burst read (many samples delivered at once, all with almost
// the same arrival time) cannot produce a wild scale.
double measureScaleFromSpan(double rawSpan, double localSpanUs, double expectedHz);

// Snaps a measured ratio onto the nearest known driver unit (1.0 us, 1e-3 ns,
// 1/24 ticks) when it is within 20%.
//
// The tolerance is generous on purpose: the "real time" half of the ratio is a
// host wall-clock arrival time, and the USB CDC link delivers samples in bursts,
// so a short calibration window routinely measures 10-15% away from the true
// ratio.  A 5% window let a 0.877 measurement (true value 1.0) through
// unsnapped, after which the IMU timeline drifted 12% against the camera and
// every colour/IMU match failed.
//
// 20% still separates the three candidates by a wide margin: 1.0, 0.001, 0.0417.
double snapToKnownScale(double measured);

}  // namespace da
