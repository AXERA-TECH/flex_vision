#include "source_status.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

namespace da {
namespace {

std::string lower(const std::string& text) {
  std::string out = text;
  for (char& c : out) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return out;
}

double median(std::deque<double> values) {
  std::vector<double> ordered(values.begin(), values.end());
  std::sort(ordered.begin(), ordered.end());
  return ordered[ordered.size() / 2];
}

// Publishes a new rate into status->fps at a bounded pace.
//
// Adopting the window statistic directly made the digits jump; a plain low-pass
// filter applied on every UI frame then made them crawl.  This does both: the
// statistic is only sampled every kFpsPublishInterval, and each sample moves the
// displayed value by a fixed fraction of the gap to it.
void publishSmoothed(SourceStatus* status, FpsState* state, double rawFps, double now) {
  if (!state->hasSmoothed) {
    state->smoothedFps = rawFps;
    state->hasSmoothed = true;
    state->lastPublish = now;
    status->fps = rawFps;
    return;
  }
  if (now - state->lastPublish < kFpsPublishInterval) return;
  state->lastPublish = now;
  state->smoothedFps += kFpsSmoothingAlpha * (rawFps - state->smoothedFps);
  // Drop the residual when the difference is below display resolution, so the
  // value settles exactly on the true rate instead of creeping by 0.01 forever.
  if (std::fabs(rawFps - state->smoothedFps) < 0.05) {
    state->smoothedFps = rawFps;
  }
  status->fps = state->smoothedFps;
}

}  // namespace

void observePtsDelta(FpsState* state, double deltaUs) {
  // Plausibility gate: a restart or clock jump shows up as a huge gap and would
  // otherwise pin the reading at ~1 fps for a whole window.
  if (deltaUs < 1000.0 || deltaUs > 1000000.0) return;
  state->deltas.push_back(deltaUs);
  while (state->deltas.size() > static_cast<size_t>(kFpsPtsSamples)) {
    state->deltas.pop_front();
  }
}

void updateFps(SourceStatus* status, FpsState* state, double now,
               std::optional<double> ptsUs) {
  if (ptsUs.has_value() && ptsUs.value() > 0) {
    if (state->lastPts.has_value() && ptsUs.value() > state->lastPts.value()) {
      observePtsDelta(state, ptsUs.value() - state->lastPts.value());
    }
    state->lastPts = ptsUs.value();
  }

  if (state->deltas.size() >= static_cast<size_t>(kFpsMinSamples)) {
    const double med = median(state->deltas);
    const double rawFps = med > 0.0 ? 1000000.0 / med : 0.0;
    // Count the intervals that are far longer than typical.  A median rate
    // hides those completely, so surface them separately: this is the only way
    // an operator can tell "steady 30 fps" from "30 fps average with a 10-frame
    // hole in it".
    //
    // IMPORTANT: a long gap must be measured against the NOMINAL frame period,
    // not against the window median.  Using `med * kDropAlertRatio` made the
    // indicator self-sustaining: when enough long gaps entered the window they
    // pulled the median up, which raised the threshold, which kept the old gaps
    // "long", so the percentage never returned to zero even after the stream had
    // fully recovered (reported as "30.0fps with drop38%").
    //
    // The window is also age-limited below, so a burst of stalls cannot linger
    // for the rest of the run.
    const double nominal = 1000000.0 / kNominalFps;
    const double limit = nominal * kDropAlertRatio;
    int longGaps = 0;
    for (double d : state->deltas) {
      if (d > limit) ++longGaps;
    }
    status->dropPct =
        longGaps >= kDropAlertMin
            ? 100.0 * static_cast<double>(longGaps) / static_cast<double>(state->deltas.size())
            : 0.0;
    publishSmoothed(status, state, rawFps, now);
    return;
  }

  // Not enough deltas yet (just started): fall back to the window counter so the
  // status bar shows something meaningful within the first second.
  state->win.emplace_back(now, status->frames);
  while (state->win.size() > static_cast<size_t>(kFpsWinSamples)) {
    state->win.pop_front();
  }
  while (state->win.size() > 2 && now - state->win.front().first > 2.0) {
    state->win.pop_front();
  }
  if (!state->win.empty() && now - state->win.front().first >= 1.0) {
    const double span = now - state->win.front().first;
    const double rawFps = span > 0.0
                              ? static_cast<double>(status->frames - state->win.front().second) / span
                              : 0.0;
    publishSmoothed(status, state, rawFps, now);
  }
}

void updateImuFps(SourceStatus* status, FpsState* state, double now, long long frames) {
  // Count real samples over the local monotonic clock.  The device timestamps are
  // NOT used: their unit depends on the driver (this board reports microseconds
  // where the Python defaults assume nanoseconds) and a wrong assumption scaled
  // the displayed rate by 1000.
  state->win.emplace_back(now, frames);
  while (state->win.size() > static_cast<size_t>(kFpsWinSamples)) {
    state->win.pop_front();
  }
  // A 2 s window keeps the number steady without lagging a real change much.
  while (state->win.size() > 2 && now - state->win.front().first > 2.0) {
    state->win.pop_front();
  }
  if (state->win.size() < 2) return;
  const double span = now - state->win.front().first;
  if (span < 1.0) return;  // not enough history yet

  const double rawFps = static_cast<double>(frames - state->win.front().second) / span;
  if (rawFps <= 0.0) return;
  publishSmoothed(status, state, rawFps, now);
}

void resetFpsIfStale(SourceStatus* status, FpsState* state, double now, double threshold) {
  if (status->lastUpdate <= 0.0) return;
  if (now - status->lastUpdate <= threshold) return;
  // The source went quiet: drop the estimate instead of advertising a rate that
  // is no longer being produced.  The state already reads STALE.
  status->fps = 0.0;
  status->dropPct = 0.0;
  state->hasSmoothed = false;
  state->deltas.clear();
  state->win.clear();
  state->lastPts.reset();
}

void refreshVideoStatus(SourceStatus* status, long long okFrames, double lastUpdate,
                        double now, double threshold) {
  if (status->state == State::Disabled || status->state == State::Offline) return;
  if (okFrames == 0) {
    status->state = State::Connecting;
    return;
  }
  status->lastUpdate = lastUpdate;
  status->frames = okFrames;
  if (status->state == State::Error) return;
  status->state = (now - lastUpdate) <= threshold ? State::Ok : State::Stale;
}

void refreshImuStatus(SourceStatus* status, double lastOk, long long frames, double now,
                      double threshold) {
  if (status->state == State::Disabled || status->state == State::Offline) return;
  if (lastOk <= 0.0) {
    status->state = State::Connecting;
    return;
  }
  status->lastUpdate = lastOk;
  status->frames = frames;
  status->state = (now - lastOk) <= threshold ? State::Ok : State::Stale;
}

void TransitionLogger::log(const SourceStatus& status) {
  const std::pair<State, std::string> current{status.state, status.detail};
  auto it = previous_.find(status.name);
  if (it != previous_.end() && it->second == current) return;
  previous_[status.name] = current;

  const std::string name = lower(status.name);
  if (status.detail.empty()) {
    std::printf("%s: %s\n", name.c_str(), stateName(status.state));
  } else {
    std::printf("%s: %s (%s)\n", name.c_str(), stateName(status.state),
                status.detail.c_str());
  }
  std::fflush(stdout);
}

}  // namespace da
