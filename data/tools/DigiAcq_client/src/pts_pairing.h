// Colour/depth PTS pairing state machine.
//
// Ported branch-by-branch from SyncTracker in python_ref/_sync_mode.py (222
// lines).  This is the highest-risk module in the project, so every rule is
// preserved verbatim rather than "simplified":
//
//   * fixed-offset learning (the two PTS domains differ by a constant),
//   * acceptance on the RAW gap, never the offset-corrected one,
//   * newest-first scan (head-first advanced the picture by two frames),
//   * _consume_through (drop everything up to and including the pair),
//   * offset snapping to whole frame periods,
//   * forced drain only when both deques are full,
//   * one pair per rendered frame (the caller takes exactly one).
//
// Python's round() is round-half-to-even, whereas std::round() is
// half-away-from-zero.  offsetLock() below uses nearbyint() with the default
// FE_TONEAREST mode so the learned offset matches the Python build bit for bit.
#pragma once

#include <cstddef>
#include <deque>
#include <optional>

namespace da {

// 30 fps sensor trigger; used to snap the learned offset onto a whole frame so
// the tracker cannot aim one frame off.
inline constexpr double kFramePeriodUs = 33333.0;
// Maximum colour/depth raw PTS gap accepted as a valid pair, in frame periods.
// Half a frame: the measured same-capture residual is 1008us and a genuine
// one-frame slip is 32325us, so this sits safely between them.
inline constexpr double kPairMaxLatencyFrames = 0.5;
inline constexpr double kPairExactToleranceUs = kFramePeriodUs * kPairMaxLatencyFrames;

struct ColorItem {
  // The 6-camera module's stamp (AXTS timestamp_us).  "6-cam" everywhere in this
  // project means this number.
  double ptsUs = 0.0;
  long long seq = 0;
  size_t payload = 0;   // index into the caller's frame store
  // The stereo module's stamp for the SAME capture (AXTS stereo_pts_us, v2).
  double stereoPtsUs = 0.0;

  // ---- Sync design for this board ----------------------------------------
  //
  // The depth stream's stamps used to run ~99 ms (2.97 frame periods) BEHIND the
  // mosaic's 6-cam stamps.  The sync design for that layout was:
  //
  //   1. discard the first few depth frames (default 3) so the two stamp
  //      sequences line up, and
  //   2. key the pairing on the RAW 6-cam stamp.
  //
  // NOTE (2026-11 board firmware): the offset is gone - the two modules are now
  // stamped on one time base, so the drop step is a no-op.  The pairing key is
  // still the raw 6-cam stamp, which is what makes the design work either way.

  // Measured per-frame gap between the two modules' stamps (6-cam minus stereo).
  // Exposed for diagnostics only; it reads 0 on the current firmware.
  double vinOffsetUs() const { return stereoPtsUs > 0.0 ? ptsUs - stereoPtsUs : 0.0; }

  // The pairing key: the RAW 6-cam stamp.
  double depthKeyUs() const { return ptsUs; }
};

struct DepthItem {
  double ptsUs = 0.0;
  long long seq = 0;
  size_t payload = 0;
};

struct PairResult {
  ColorItem color;
  DepthItem depth;
  double deltaUs = 0.0;      // offset-corrected colour-minus-depth
  double rawDeltaUs = 0.0;   // raw colour-minus-depth
  double offsetUs = 0.0;     // the learned offset in force for this pair
};

class SyncTracker {
 public:
  void reset();

  // Takes at most one pair.  Mutates both deques (pops matched/parked heads).
  // `maxDepth` is the deque capacity the caller enforces (Python: maxlen).
  std::optional<PairResult> take(std::deque<ColorItem>* colors,
                                 std::deque<DepthItem>* depths,
                                 size_t maxDepth, double thresholdUs);

  bool hasOffset() const { return offsetUs_.has_value(); }
  double offsetUs() const { return offsetUs_.value_or(0.0); }
  long long samples() const { return samples_; }

 private:
  double delta(double colorPts, double depthPts) const;

  std::optional<double> offsetUs_;
  long long samples_ = 0;
  int stall_ = 0;
};

// One shared tracker, matching the module-level _SYNC_TRACKER in Python.
SyncTracker& globalSyncTracker();

// Convenience wrapper around globalSyncTracker().
std::optional<PairResult> takeSyncedPair(std::deque<ColorItem>* colors,
                                         std::deque<DepthItem>* depths,
                                         double thresholdUs);

}  // namespace da
