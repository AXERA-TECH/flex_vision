#include "pts_history.h"

#include <cmath>

namespace da {

bool PtsHistory::add(const TimedSample& sample) {
  if (!samples_.empty() && sample.ptsUs == samples_.back().ptsUs) return false;

  if (!samples_.empty() && sample.ptsUs < samples_.back().ptsUs) {
    auto it = samples_.begin();
    for (; it != samples_.end(); ++it) {
      if (it->ptsUs > sample.ptsUs) break;
    }
    samples_.insert(it, sample);
  } else {
    samples_.push_back(sample);
  }

  const double cutoff = samples_.back().ptsUs - historyUs_;
  while (!samples_.empty() && samples_.front().ptsUs < cutoff) {
    samples_.pop_front();
  }
  return true;
}

const TimedSample* PtsHistory::latest() const {
  return samples_.empty() ? nullptr : &samples_.back();
}

const TimedSample* PtsHistory::nearest(double targetUs) const {
  if (samples_.empty()) return nullptr;
  const TimedSample* best = nullptr;
  double bestDelta = 0.0;
  for (const TimedSample& sample : samples_) {
    const double delta = std::fabs(sample.ptsUs - targetUs);
    if (best == nullptr || delta < bestDelta) {
      best = &sample;
      bestDelta = delta;
      if (delta == 0.0) break;
    }
  }
  return best;
}

}  // namespace da
