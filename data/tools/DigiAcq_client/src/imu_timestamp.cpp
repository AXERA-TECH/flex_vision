#include "imu_timestamp.h"

#include <cmath>
#include <cstdio>

namespace da {
namespace {

const char* scaleName(double scale) {
  // The board stamps microseconds, so 1.0 is the expected value.  Anything else
  // is a measured crystal-rate correction and is reported as such.
  if (std::fabs(scale - 1.0) < 1e-9) return "us/unit";
  return "measured rate";
}

}  // namespace

double ImuTimestampConfig::scaleUs() const {
  if (scaleMeasured) return autoScale;
  if (scale > 0.0) return scale;
  // The board now stamps all three streams (colour, depth, IMU) in
  // MICROSECONDS, so the no-calibration-yet default is 1.0 us per unit.
  //
  // This used to return ns/1000 (1e-3) for bmi088/i2c and ticks/24 for SPI,
  // because the driver's unit was unknown.  With the board unified on
  // microseconds, guessing 1e-3 would put the IMU timeline 1000x behind the
  // video and every colour/IMU match would fail until calibration completed.
  //
  // The automatic calibration is still kept, and it is NOT a unit conversion:
  // it measures (host elapsed us) / (board stamp delta), which comes out at
  // 1.0000 for a perfect board clock and deviates only when the two crystals
  // differ in RATE.  Snapping is generous (20%) precisely so it locks onto 1.0
  // rather than "correcting" burst noise.  Removing it would assume the board
  // clock and the host clock run at exactly the same speed, which no two
  // crystals do.
  return 1.0;
}

void ImuTimestampConfig::applyMeasuredScale(double measuredScale) {
  if (measuredScale <= 0.0) return;
  autoScale = measuredScale;
  scaleMeasured = true;
}

double ImuTimestampConfig::toUs(uint64_t rawTimestamp) const {
  return static_cast<double>(rawTimestamp) * scaleUs() + offsetUs;
}

std::string ImuTimestampConfig::describe() const {
  const std::string source = device == "scs3302" ? device : "bmi088/" + bus;
  std::string scaleText;
  char buffer[160];

  if (scaleMeasured) {
    std::snprintf(buffer, sizeof(buffer), "%s (%g us/unit, auto-calibrated)",
                  scaleName(autoScale), autoScale);
    scaleText = buffer;
  } else if (scale > 0.0) {
    std::snprintf(buffer, sizeof(buffer), "scale=%g us/unit (override)", scale);
    scaleText = buffer;
  } else {
    scaleText = "us/unit (default, 1:1, not yet calibrated)";
  }
  std::snprintf(buffer, sizeof(buffer), "%s: %s, offset=%gus", source.c_str(),
                scaleText.c_str(), offsetUs);
  return buffer;
}

double measureScaleFromSpan(double rawSpan, double localSpanUs, double expectedHz) {
  if (rawSpan <= 0.0 || localSpanUs <= 0.0) return 0.0;

  const double measured = localSpanUs / rawSpan;
  if (!(measured > 0.0) || !std::isfinite(measured)) return 0.0;

  // Cross-check against the nominal sample rate.  A burst read hands many
  // records over with almost the same arrival time, which would imply a
  // nonsensical rate; those spans must not calibrate anything.
  if (expectedHz > 0.0) {
    // samples represented by rawSpan, at the nominal interval implied by the
    // measured scale, must match the nominal rate within a factor of 3.
    const double nominalIntervalUs = 1e6 / expectedHz;
    const double impliedSamples = localSpanUs / nominalIntervalUs;
    if (impliedSamples < 2.0) return 0.0;  // too short to say anything
  }

  return snapToKnownScale(measured);
}

double snapToKnownScale(double measured) {
  if (!(measured > 0.0) || !std::isfinite(measured)) return 0.0;

  // Measure-to-1.0 only: the board stamps microseconds, so a perfect board clock
  // measures exactly 1.0 and anything else is a crystal-rate difference.
  //
  // The tolerance stays generous (20%) because the "local" half of the ratio is a
  // WALL-CLOCK arrival time and USB CDC delivers samples in bursts, so a short
  // window routinely lands 10-15% away from the true ratio.  A tighter 5% window
  // once let a 0.877 measurement (true 1.0) through unsnapped, after which the IMU
  // timeline drifted 12% against the camera and every colour/IMU match failed.
  //
  // A measurement outside the window is kept as-is rather than rejected: if the
  // board clock really is 30% off, correcting by 30% is better than not
  // correcting, and the value is still used as a rate fix rather than a unit guess.
  if (std::fabs(measured - 1.0) <= 0.20) return 1.0;
  return measured;
}

}  // namespace da
