#include "pts_pairing.h"

#include <cfenv>
#include <cmath>

namespace da {
namespace {

// Python's int(): truncation toward zero.
long long pyInt(double value) { return static_cast<long long>(value); }

// Python's round() with no ndigits returns an INT, so the subsequent
// `* FRAME_PERIOD_US` turns an integer 0 into a positive 0.0.  nearbyint()
// would return -0.0 for a small negative input and print as "-0"; collapsing
// the zero case reproduces the Python result bit for bit.
double snapToFrame(double rawUs) {
  const double steps = std::nearbyint(rawUs / kFramePeriodUs);  // Python: round -> int
  if (steps == 0.0) return 0.0;
  return steps * kFramePeriodUs;
}

// Python's `_consume_through`: drop queue[0..idx] inclusive.  Anything older
// than the returned pair has already missed its counterpart and can only ever
// produce a one-frame-off match later.
void consumeThrough(std::deque<ColorItem>* queue, size_t idx) {
  for (size_t i = 0; i <= idx && !queue->empty(); ++i) queue->pop_front();
}

void consumeThrough(std::deque<DepthItem>* queue, size_t idx) {
  for (size_t i = 0; i <= idx && !queue->empty(); ++i) queue->pop_front();
}

}  // namespace

void SyncTracker::reset() {
  offsetUs_.reset();
  samples_ = 0;
  stall_ = 0;
}

double SyncTracker::delta(double colorPts, double depthPts) const {
  const double raw = colorPts - depthPts;
  return raw - offsetUs_.value_or(0.0);
}

std::optional<PairResult> SyncTracker::take(std::deque<ColorItem>* colors,
                                            std::deque<DepthItem>* depths,
                                            size_t maxDepth, double thresholdUs) {
  if (colors->empty() || depths->empty()) return std::nullopt;

  // Prefer an EXACT timestamp match before anything else: a stereo tile and the
  // depth map of one capture are stamped with the same left VIN PTS, so an
  // exact hit is the only pairing that proves alignment.
  //
  // The key is depthKeyUs(), i.e. the eye-pair time, NOT the mosaic time.  See
  // the comment on ColorItem: the mosaic stamp sits three frame periods after
  // the depth stamp, so keying on it selects a depth map from a different
  // capture while still producing a harmless-looking sub-frame residual.
  //
  // Scan NEWEST first.  With an 8-slot history and a viewer that renders faster
  // than the 30 fps input, scanning head-first always returned a frame a few
  // slots old, so the picture advanced by 2 each render - that reads as
  // stutter even though the board is a perfectly steady 30 fps.
  bool haveExact = false;
  double exactDistance = 0.0;
  size_t exactCi = 0;
  size_t exactDi = 0;
  bool haveBest = false;
  double bestDistance = 0.0;
  size_t bestCi = 0;
  size_t bestDi = 0;
  double bestDelta = 0.0;

  for (size_t ciPlus = colors->size(); ciPlus-- > 0;) {
    const double colorPts = (*colors)[ciPlus].depthKeyUs();
    for (size_t diPlus = depths->size(); diPlus-- > 0;) {
      const double depthPts = (*depths)[diPlus].ptsUs;
      if (pyInt(colorPts) == pyInt(depthPts)) {
        haveExact = true;
        exactDistance = 0.0;
        exactCi = ciPlus;
        exactDi = diPlus;
        break;
      }
      const double d = delta(colorPts, depthPts);
      const double distance = std::fabs(d);
      if (!haveBest || distance < bestDistance) {
        haveBest = true;
        bestDistance = distance;
        bestCi = ciPlus;
        bestDi = diPlus;
        bestDelta = d;
      }
    }
    if (haveExact) break;
  }
  if (haveExact) {
    haveBest = true;
    bestDistance = exactDistance;
    bestCi = exactCi;
    bestDi = exactDi;
    bestDelta = 0.0;
  }

  // Before any offset is known, also track the closest pair by raw PTS so the
  // baseline latency can be learned from it directly.  Note the Python code
  // scans old-to-new here, and keeps the FIRST minimum (`<`), so the index
  // found is the oldest of any equal-distance set.
  bool haveRawBest = false;
  double rawBestDelta = 0.0;
  if (!offsetUs_.has_value() && haveBest) {
    for (size_t ci = 0; ci < colors->size(); ++ci) {
      const double colorPts = (*colors)[ci].depthKeyUs();
      for (size_t di = 0; di < depths->size(); ++di) {
        const double raw = colorPts - (*depths)[di].ptsUs;
        if (!haveRawBest || std::fabs(raw) < std::fabs(rawBestDelta)) {
          haveRawBest = true;
          rawBestDelta = raw;
        }
      }
    }
  }

  // Accept the best candidate only when it lands inside the caller's window.
  //
  // The gap measured here is already offset-compensated: depthKeyUs() keys on
  // the 6-cam stamp, so a genuine same-capture pair sits at ~0 once the learned
  // offset is applied.  Anything looser handed the renderer two different
  // captures.
  bool paired = haveBest && bestDistance <= thresholdUs;

  // Judge on the RAW gap, never on the offset-corrected one: the learned offset
  // exists to absorb the pipeline's fixed latency, not to excuse a pair that
  // came from two different captures.
  if (haveBest) {
    const double rawGap =
        (*colors)[bestCi].depthKeyUs() - (*depths)[bestDi].ptsUs;
    if (std::fabs(rawGap) > kPairExactToleranceUs) paired = false;
  }

  if (paired) {
    const size_t ci = bestCi;
    const size_t di = bestDi;
    double d = bestDelta;
    if (!offsetUs_.has_value()) {
      // First lock: adopt the raw delta, snapped to whole frame periods.  An
      // arbitrary first delta aimed the tracker one frame off and produced a
      // permanent +33ms / 0ms flip-flop.
      offsetUs_ = snapToFrame((*colors)[ci].depthKeyUs() - (*depths)[di].ptsUs);
      samples_ = 1;
      d = delta((*colors)[ci].depthKeyUs(), (*depths)[di].ptsUs);
    } else {
      ++samples_;
    }
    stall_ = 0;
    PairResult result;
    result.color = (*colors)[ci];
    result.depth = (*depths)[di];
    result.rawDeltaUs = result.color.depthKeyUs() - result.depth.ptsUs;
    result.deltaUs = d;
    result.offsetUs = offsetUs_.value_or(0.0);
    consumeThrough(colors, ci);
    consumeThrough(depths, di);
    return result;
  }

  // Nothing inside the threshold.  Learn the offset while the queues fill up,
  // then force the closest pair so the picture keeps updating.
  ++stall_;
  if (!offsetUs_.has_value() && stall_ >= 3 && haveRawBest) {
    // Snap the baseline to a whole number of frame periods.  Adopting the raw
    // gap verbatim let a fractional offset such as 16666us cancel a genuine
    // half-frame mismatch.
    //
    // With the module offset already removed by depthKeyUs(), that baseline is
    // zero: the stereo and depth stamps of one capture are identical.  A
    // frame-sized "best" therefore means the two queues have not overlapped
    // yet, so keep the baseline at zero and search again.
    if (std::fabs(rawBestDelta) <= kPairExactToleranceUs) {
      offsetUs_ = snapToFrame(rawBestDelta);
    } else {
      offsetUs_ = 0.0;
    }
    samples_ = 0;
    stall_ = 0;
    return std::nullopt;
  }

  if (stall_ >= 5 && haveBest && colors->size() >= maxDepth &&
      depths->size() >= maxDepth) {
    // Only force a pair when the timestamps actually match.  Forcing the
    // "closest" one instead handed the renderer frames from DIFFERENT captures
    // whenever a queue was half full.
    const double rawGap = (*colors)[bestCi].depthKeyUs() - (*depths)[bestDi].ptsUs;
    if (std::fabs(rawGap) <= kPairExactToleranceUs) {
      PairResult result;
      result.color = (*colors)[bestCi];
      result.depth = (*depths)[bestDi];
      result.rawDeltaUs = rawGap;
      result.deltaUs = bestDelta;
      result.offsetUs = offsetUs_.value_or(0.0);
      consumeThrough(colors, bestCi);
      consumeThrough(depths, bestDi);
      stall_ = 0;
      return result;
    }
  }

  // Nothing could be paired this round: drop the older head so the queues keep
  // moving, otherwise both fill up and nothing is ever shown again.
  //
  // Compare RAW capture times: whichever head is older has already missed its
  // counterpart and can only mispair from here on.  (The old test subtracted
  // the offset, which shrank the effective window below the board's real gap
  // and deadlocked both queues at maxlen.)
  //
  // The colour side must use depthKeyUs() here too: the mosaic stamp runs three
  // frame periods ahead of the depth stamp, so comparing mosaic time against
  // depth time popped the colour head long before its partner had arrived.
  if ((*colors)[0].depthKeyUs() <= (*depths)[0].ptsUs) {
    colors->pop_front();
  } else {
    depths->pop_front();
  }
  return std::nullopt;
}

SyncTracker& globalSyncTracker() {
  static SyncTracker tracker;
  return tracker;
}

std::optional<PairResult> takeSyncedPair(std::deque<ColorItem>* colors,
                                         std::deque<DepthItem>* depths,
                                         double thresholdUs) {
  return globalSyncTracker().take(colors, depths, 8, thresholdUs);
}

}  // namespace da
