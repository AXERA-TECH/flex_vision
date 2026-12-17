#include "constants.h"

#include <chrono>

namespace da {

double monotonicSeconds() {
  using clock = std::chrono::steady_clock;
  static const clock::time_point start = clock::now();
  return std::chrono::duration<double>(clock::now() - start).count();
}

const char* stateName(State state) {
  switch (state) {
    case State::Disabled:
      return "DISABLED";
    case State::Connecting:
      return "CONNECTING";
    case State::Ok:
      return "OK";
    case State::Stale:
      return "STALE";
    case State::Offline:
      return "OFFLINE";
    case State::Error:
      return "ERROR";
  }
  return "DISABLED";
}

Bgr stateColor(State state) {
  switch (state) {
    case State::Disabled:
      return Bgr{150, 150, 150};
    case State::Connecting:
      return Bgr{255, 200, 0};  // (0,200,255) RGB -> BGR
    case State::Ok:
      return Bgr{80, 200, 80};
    case State::Stale:
      return Bgr{255, 200, 0};
    case State::Offline:
      return Bgr{230, 80, 80};
    case State::Error:
      return Bgr{230, 80, 80};
  }
  return Bgr{150, 150, 150};
}

}  // namespace da
