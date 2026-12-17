// Status helpers: FPS / drop estimation and state transitions.
//
// Ported from update_fps()/refresh_video_status()/refresh_imu_status()/
// log_transition() in python_ref/DigiAcq_client.py, with two deliberate changes:
// the displayed rate is SMOOTHED, and the IMU rate no longer trusts the device
// timestamps.
//
// Why smoothing is needed
// -----------------------
// The median of PTS deltas is already robust against a single outlier, but it
// still moves whenever the window composition changes (a frame arrives late, the
// reader drops one, the encoder hiccups).  Printed on every UI frame that reads
// as a jumping number nobody can judge: "29.8 / 33.2 / 30.1 / 24.6" and the
// operator cannot tell a genuine fps drop from measurement noise.
//
// The display therefore mixes the window statistic into an exponential moving
// average at a bounded rate:
//   * the statistic itself stays the MEDIAN of recent deltas (outlier-proof);
//   * publishing happens at most every kFpsPublishInterval seconds;
//   * each publish moves the shown value by at most kFpsSmoothingAlpha of the
//     difference, so one bad window is damped instead of shown;
//   * the first value is adopted directly, so the display does not crawl up from
//     zero for a second after start-up.
// The number therefore lags a real change by about 1/alpha publishes (~1 s at
// the defaults).  That is the intended trade-off.
//
// Why the IMU rate does not use device timestamps
// -----------------------------------------------
// The BMI088 on this board reports MICROSECONDS, while the Python defaults (and
// therefore the ported code) assume NANOSECONDS for bmi088/i2c.  Dividing by the
// wrong unit scaled the measured rate by 1000 and printed "399648 fps".  Counting
// real samples against the local monotonic clock is unit-free, so the displayed
// number is correct whatever the driver reports.
//
// Two estimators are kept per source:
//   * PTS delta (video): the board stamps every frame with a monotonic capture
//     time, so the median delta is the board's true output interval and is
//     immune to host-side queueing.  A frame counter cannot do this - the reader
//     pushes whole JPEGs into a drop-oldest queue, so the counter jumps in
//     bursts (0 frames one round, 4 the next).
//   * Sample-count window (IMU): its serial link delivers single samples, never
//     bursts.
#pragma once

#include <deque>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>

#include "constants.h"

namespace da {

// How often the smoothed value is allowed to move, in seconds.  Four updates per
// second is fast enough to follow a real change and slow enough that the digits
// do not flicker.
inline constexpr double kFpsPublishInterval = 0.25;
// Fraction of the difference absorbed per publish.  0.35 reaches ~90% of a step
// change in 5 publishes (~1.25 s).
inline constexpr double kFpsSmoothingAlpha = 0.35;

struct FpsState {
  std::deque<double> deltas;                     // last kFpsPtsSamples deltas
  std::optional<double> lastPts;
  std::deque<std::pair<double, long long>> win;  // (time, frames), local clock

  // Smoothing state for the displayed value.
  double smoothedFps = 0.0;
  bool hasSmoothed = false;
  double lastPublish = 0.0;
};

// Feeds one PTS delta directly.  Video sources can consume several frames per UI
// round; feeding every delta (not just the last PTS) keeps the window honest when
// a round happens to drain two frames.
void observePtsDelta(FpsState* state, double deltaUs);

// Updates `status.fps` (smoothed) and `status.dropPct` (raw window statistic).
// `ptsUs` is the newest source PTS seen this round; std::nullopt means no sample
// arrived from that source.
void updateFps(SourceStatus* status, FpsState* state, double now, std::optional<double> ptsUs);

// IMU rate estimator: samples per second of the local monotonic clock.  Unit-free
// on purpose - see the header comment.
void updateImuFps(SourceStatus* status, FpsState* state, double now, long long frames);

// Hides the rate when a source has been silent for longer than `threshold`, so a
// dead stream cannot keep advertising its last value.
void resetFpsIfStale(SourceStatus* status, FpsState* state, double now, double threshold);

void refreshVideoStatus(SourceStatus* status, long long okFrames, double lastUpdate,
                        double now, double threshold);

void refreshImuStatus(SourceStatus* status, double lastOk, long long frames, double now,
                      double threshold);

// Prints a line only when (state, detail) changed since the previous call.
class TransitionLogger {
 public:
  void log(const SourceStatus& status);

 private:
  std::unordered_map<std::string, std::pair<State, std::string>> previous_;
};

}  // namespace da
