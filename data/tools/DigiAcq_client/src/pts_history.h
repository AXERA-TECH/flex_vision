// Monotonic PTS history with nearest-sample lookup.
//
// Ported 1:1 from PtsHistory in python_ref/ts_align.py, including the
// out-of-order insert: a driver may repeat a tick or step backwards (FIFO
// flush, counter wrap).  Dropping such samples silently froze the window,
// because every later sample then compared "not greater" against the stale
// tail and was rejected too - colour/IMU matching then stopped for good.
#pragma once

#include <cstddef>
#include <deque>
#include <vector>

namespace da {

struct TimedSample {
  double ptsUs = 0.0;
  long long index = 0;  // caller-defined payload slot
};

class PtsHistory {
 public:
  explicit PtsHistory(double historyUs = 1000000.0) : historyUs_(historyUs) {}

  size_t size() const { return samples_.size(); }
  bool empty() const { return samples_.empty(); }
  void clear() { samples_.clear(); }

  // Returns false only for a byte-identical duplicate of the newest sample.
  bool add(const TimedSample& sample);

  const TimedSample* latest() const;
  const TimedSample* nearest(double targetUs) const;

 private:
  double historyUs_;
  std::deque<TimedSample> samples_;
};

}  // namespace da
