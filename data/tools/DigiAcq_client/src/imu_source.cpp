#include "imu_source.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <vector>

namespace da {
namespace {

constexpr double kScs3302AccLsbPerG = 2048.0;
constexpr double kScs3302GyroLsbPerDps = 28.571428571428573;
constexpr double kScs3302AccRangeG = 16.0;
constexpr double kScs3302GyroRangeDps = 1000.0;

double accLsbFor(int range) {
  switch (range) {
    case 3:
      return 10920.0;
    case 6:
      return 5460.0;
    case 12:
      return 2730.0;
    case 24:
      return 1365.0;
    default:
      return 10920.0;
  }
}

double gyroLsbFor(int range) {
  switch (range) {
    case 125:
      return 262.144;
    case 250:
      return 131.072;
    case 500:
      return 65.536;
    case 1000:
      return 32.768;
    case 2000:
      return 16.384;
    default:
      return 16.384;
  }
}

// Minimal JSON array reader for the calibration file.  The Python version used
// the json module; the file is machine-written, so a targeted scan is enough
// and keeps the core dependency-free.
bool readArray(const std::string& text, const std::string& key, double out[3]) {
  const std::string needle = "\"" + key + "\"";
  size_t pos = text.find(needle);
  if (pos == std::string::npos) return false;
  pos = text.find('[', pos);
  if (pos == std::string::npos) return false;
  const size_t end = text.find(']', pos);
  if (end == std::string::npos) return false;

  const std::string body = text.substr(pos + 1, end - pos - 1);
  std::vector<double> values;
  std::stringstream stream(body);
  std::string token;
  while (std::getline(stream, token, ',')) {
    char* parseEnd = nullptr;
    const double value = std::strtod(token.c_str(), &parseEnd);
    if (parseEnd == token.c_str()) return false;
    values.push_back(value);
  }
  if (values.size() != 3) return false;
  for (int i = 0; i < 3; ++i) out[i] = values[static_cast<size_t>(i)];
  return true;
}

}  // namespace

bool loadCalibration(const std::string& path, BiasCalibration* out, std::string* error) {
  std::ifstream input(path);
  if (!input) {
    if (error) *error = "cannot open " + path;
    return false;
  }
  std::stringstream buffer;
  buffer << input.rdbuf();
  const std::string text = buffer.str();

  BiasCalibration calibration;
  if (!readArray(text, "acc_bias_g", calibration.accG)) {
    if (error) *error = "bias arrays must contain three values";
    return false;
  }
  if (!readArray(text, "gyro_bias_dps", calibration.gyroDps)) {
    if (error) *error = "bias arrays must contain three values";
    return false;
  }
  *out = calibration;
  return true;
}

ImuSource::ImuSource(const Config& cfg, SourceStatus* status)
    : cfg_(cfg), status_(status), invertAxis_(cfg.invertAxisIndex()) {
  historyUs_ = cfg.imuHistoryMs * 1000.0;
  tsConfig_.device = cfg.imuDevice;
  tsConfig_.bus = cfg.imuBus;
  tsConfig_.scale = cfg.imuTsScale;
  tsConfig_.offsetUs = cfg.imuTsOffsetUs;

  if (cfg.imuDevice == "scs3302") {
    accLsb_ = kScs3302AccLsbPerG * kScs3302AccRangeG / cfg.scs3302AccRange;
    gyroLsb_ = kScs3302GyroLsbPerDps * kScs3302GyroRangeDps / cfg.scs3302GyroRange;
    sampleHz_ = cfg.sampleHz > 0.0 ? cfg.sampleHz : 120.0;
  } else {
    accLsb_ = accLsbFor(cfg.accRange);
    gyroLsb_ = gyroLsbFor(cfg.gyroRange);
    sampleHz_ = cfg.sampleHz > 0.0 ? cfg.sampleHz : 100.0;
  }
}

ImuSource::~ImuSource() { stop(); }

void ImuSource::prepare(const std::string& executableDir) {  if (cfg_.ahrs != "none") {
    // Explicit --sample-hz wins; 0 derives from the device (bmi088: 100,
    // scs3302: 120).  This is what the Python code does, even though the README
    // suggests --sample-hz 200.
    ahrs_.reset(new Ahrs(cfg_.ahrs, cfg_.ahrsKp, cfg_.ahrsBeta, 1.0 / sampleHz_));
  }

  if (cfg_.noCalibration) {
    calibrationSkipped_ = true;
    std::printf("imu: calibration file not used (--no-calibration); "
                "accelerometer bias is NOT compensated\n");
    std::fflush(stdout);
    return;
  }

  std::string path = cfg_.calibrationFile;
  // Remember where relative names resolve from.  The first attempt is against the
  // working directory, which is what the viewer's own lookup uses.
  baseDir_ = executableDir;
  std::ifstream probe(path);
  if (!probe.good()) {
    // A relative name resolves against the working directory, so starting the
    // viewer from elsewhere silently missed a calibration sitting next to the
    // executable.  Fall back to the executable directory before giving up.
    const bool absolute = path.size() > 1 && (path[1] == ':' || path[0] == '\\' || path[0] == '/');
    if (!absolute && !executableDir.empty()) {
      const std::string beside = executableDir + "\\" + path;
      std::ifstream besideProbe(beside);
      if (besideProbe.good()) path = beside;
    }
  }

  std::string error;
  if (loadCalibration(path, &calibration_, &error)) {
    calibrationPath_ = path;
    std::printf("imu: loaded calibration %s bias_g=[%.4f %.4f %.4f] bias_dps=[%.4f %.4f %.4f]\n",
                path.c_str(), calibration_.accG[0], calibration_.accG[1], calibration_.accG[2],
                calibration_.gyroDps[0], calibration_.gyroDps[1], calibration_.gyroDps[2]);
    std::fflush(stdout);
  } else {
    // Remember the miss so main() can warn immediately AND repeat it later: a
    // single line at start-up scrolls away among the frame logs, and the
    // operator then assumes zero bias was fine.
    calibrationMissing_ = true;
    calibrationPath_ = path;
    calibrationLoadError_ = error;
    printCalibrationWarning();
  }
}

// Absolute path the operator should pass to --calibration-file.
//
// The calibration script resolves a RELATIVE path against its own directory
// (python_ref/), not the caller's, so printing the bare filename produced a
// command that wrote the file somewhere the viewer never reads.  Resolving to an
// absolute path here makes the printed command work verbatim, wherever it is
// copied.
std::string ImuSource::calibrationFilePath() const {
  const std::string& path = calibrationPath_.empty() ? cfg_.calibrationFile : calibrationPath_;
  const bool absolute =
      path.size() > 1 && (path[1] == ':' || path[0] == '\\' || path[0] == '/');
  if (absolute) return path;
  if (!baseDir_.empty()) return baseDir_ + "\\" + path;
  return path;
}

void ImuSource::printCalibrationWarning() const {
  if (!calibrationMissing_ && !calibrationSkipped_) return;

  if (calibrationSkipped_) {
    std::fprintf(stderr, "WARNING: IMU calibration disabled by --no-calibration\n");
    std::fprintf(stderr,
                 "         accelerometer bias is NOT compensated (tilt may be off "
                 "by ~1 deg).\n");
    std::fflush(stderr);
    return;
  }

  std::fprintf(stderr, "WARNING: no IMU calibration file at %s\n",
               calibrationPath_.c_str());
  if (!calibrationLoadError_.empty()) {
    std::fprintf(stderr, "         (%s)\n", calibrationLoadError_.c_str());
  }
  std::fprintf(stderr,
               "         accelerometer bias is NOT compensated (tilt may be off "
               "by ~1 deg).\n");
  // Print the EXACT command, including the device and output file actually in
  // effect.  The ported version omitted --imu-device and --calibration-file, so
  // following it made a file the program would not pick up.
  //
  // The tool is `imu_calibrate.py`, a SINGLE self-contained file at the
  // repository root - it replaced python_ref/imu_acm_receiver.py, which was part
  // of the reference implementation that no longer ships.  It writes the file
  // wherever --output points, and the absolute path below is resolved by
  // calibrationFilePath() so the command works from any directory.
  std::fprintf(stderr,
               "         run once, keep the IMU completely still:\n"
               "           python imu_calibrate.py --port %s --imu-device %s "
               "--seconds 20 --output \"%s\" --gravity-axis %s\n",
               cfg_.imuPort.empty() ? "COMx" : cfg_.imuPort.c_str(), cfg_.imuDevice.c_str(),
               calibrationFilePath().c_str(), cfg_.accGravityAxis.c_str());
  std::fflush(stderr);
}

void ImuSource::start() {
  if (stop_.load() || thread_.joinable()) return;
  stop_.store(false);
  thread_ = std::thread([this]() { run(); });
}

void ImuSource::stop() {
  stop_.store(true);
  if (thread_.joinable()) thread_.join();
  port_.close();
}

bool ImuSource::snapshot(ImuSnapshot* out) const {
  std::lock_guard<std::mutex> guard(lock_);
  if (!hasLatest_) return false;
  if (out != nullptr) *out = latest_;
  return true;
}

// Inserts a snapshot into the rolling history, keeping it ordered.
//
// Timestamps normally increase, but a driver may repeat a tick or step
// backwards (FIFO flush, counter wrap).  Rejecting those froze the window,
// because every later sample then compared "not greater" against the stale tail
// and was rejected too.  Mirrors PtsHistory::add in python_ref/ts_align.py.
void ImuSource::addHistoryLocked(const ImuSnapshot& snapshot) {
  if (!history_.empty() && snapshot.timestampUs == history_.back().timestampUs) {
    return;  // byte-identical duplicate of the newest sample
  }

  if (!history_.empty() && snapshot.timestampUs < history_.back().timestampUs) {
    auto it = history_.begin();
    for (; it != history_.end(); ++it) {
      if (it->timestampUs > snapshot.timestampUs) break;
    }
    history_.insert(it, snapshot);
  } else {
    history_.push_back(snapshot);
  }

  const double cutoff = history_.back().timestampUs - historyUs_;
  while (!history_.empty() && history_.front().timestampUs < cutoff) {
    history_.pop_front();
  }
}

// Copies the buffered samples so a caller can analyse a SEQUENCE.
//
// --imu-axis-probe needs this: the display correction is a rotation of the frame,
// so the relationship between a raw gyro axis and a displayed angle only becomes
// visible across many samples.  A single newest sample cannot show it.
void ImuSource::historyCopy(std::deque<ImuSnapshot>* out) const {
  if (out == nullptr) return;
  std::lock_guard<std::mutex> guard(lock_);
  out->assign(history_.begin(), history_.end());
}

bool ImuSource::match(double targetUs, double maxDeltaUs, ImuSnapshot* out,
                      double* deltaUs) const {  std::lock_guard<std::mutex> guard(lock_);
  if (history_.empty()) {
    if (deltaUs != nullptr) *deltaUs = 0.0;
    return false;
  }

  // Nearest-sample matching only: IMU runs at ~100-400 Hz (10 ms or less
  // spacing), so the worst-case error is a few milliseconds, and unlike
  // interpolation this needs no sample on both sides of the target - which would
  // fail whenever the colour PTS trails the newest IMU sample.
  const ImuSnapshot* best = nullptr;
  double bestDelta = 0.0;
  for (const ImuSnapshot& sample : history_) {
    const double distance = std::fabs(sample.timestampUs - targetUs);
    if (best == nullptr || distance < bestDelta) {
      best = &sample;
      bestDelta = distance;
      if (distance == 0.0) break;
    }
  }
  if (best == nullptr) {
    if (deltaUs != nullptr) *deltaUs = 0.0;
    return false;
  }

  // Same sign convention as the depth delta: the other source minus colour, so
  // both status-bar numbers can be read the same way.
  const double delta = targetUs - best->timestampUs;
  if (deltaUs != nullptr) *deltaUs = delta;
  if (std::fabs(delta) > maxDeltaUs) return false;
  // Return the MATCHED sample, never the newest one: showing the newest while
  // claiming it is aligned with an older colour frame is exactly the
  // misalignment this history exists to prevent.
  if (out != nullptr) *out = *best;
  return true;
}

double ImuSource::timestampUsOf(uint64_t rawNs) const { return tsConfig_.toUs(rawNs); }

size_t ImuSource::historySize() const {
  std::lock_guard<std::mutex> guard(lock_);
  return history_.size();
}

// Measures the timestamp scale from the raw stream.
//
// The ratio being measured is (host wall-clock time elapsed) / (raw timestamp
// units elapsed).  The first half is an ARRIVAL time, which the USB CDC link
// delivers in bursts, so a single short window can be off by 10-15%.
//
// The measurement is therefore split into three independent windows and the
// MEDIAN is used.  A stall or burst that ruins one window then has no effect,
// which is what makes this reliable enough to lock a scale in permanently.
//
// An explicit --imu-ts-scale disables all of it.
void ImuSource::calibrateTimestampScale(uint64_t rawtimestampRaw, double arrivalSeconds) {
  if (scaleCalibrated_.load() || tsConfig_.hasExplicitScale()) return;

  // Start a fresh window on the first sample after start-up or after a window
  // closed.
  if (windowSamples_ == 0) {
    windowFirstRaw_ = rawtimestampRaw;
    windowFirstArrival_ = arrivalSeconds;
  }
  ++windowSamples_;

  // 100 samples is ~0.25 s at 400 Hz.  Three windows therefore take ~0.75 s,
  // which keeps the start-up delay short while still giving the median three
  // independent estimates to work with.  A longer window is not worth it: the
  // dominant error is CDC burstiness, which affects a 0.25 s and a 0.5 s window
  // alike, and the median across three is what removes it.
  constexpr int kWindowSamples = 100;
  constexpr size_t kWindows = 3;
  if (windowSamples_ < kWindowSamples) return;

  const double rawSpan =
      static_cast<double>(rawtimestampRaw) - static_cast<double>(windowFirstRaw_);
  const double localSpanUs = (arrivalSeconds - windowFirstArrival_) * 1e6;
  const double estimate = measureScaleFromSpan(rawSpan, localSpanUs, sampleHz_);
  windowSamples_ = 0;

  if (estimate <= 0.0) return;  // unusable window; just start another
  calibEstimates_.push_back(estimate);
  if (calibEstimates_.size() < kWindows) return;

  // Median of the windows, then snap onto a real driver unit.  Sorting three
  // values and taking the middle one is exactly the median.
  std::vector<double> sorted = calibEstimates_;
  std::sort(sorted.begin(), sorted.end());
  const double median = sorted[sorted.size() / 2];
  const double measured = snapToKnownScale(median);

  tsConfig_.applyMeasuredScale(measured);
  scaleCalibrated_.store(true);

  std::printf("imu: scale from %zu windows, raw estimates %.4f/%.4f/%.4f -> %g\n",
              calibEstimates_.size(), sorted[0], sorted[1], sorted[2], measured);
  std::fflush(stdout);

  // Drop everything recorded under the old (wrong) scale.  Those entries sit
  // ~1e3x away from the corrected values, so leaving them in the history would
  // poison nearest-sample matching for the whole history window - the very
  // problem the calibration exists to fix.
  //
  // But NOT in a way that leaves the history empty: match() returns false on an
  // empty history, and the colour stream is already being rendered by then, so
  // the status bar printed "NO MATCH" for the first ~0.6 s of every run.  The
  // samples that were just used to calibrate are already expressed in the
  // CORRECTED scale (applyMeasuredScale rewrites tsConfig_, and timestampUsOf()
  // is applied at ingest time... except for the ones already stored).
  //
  // So: keep the newest sample only, as a seed.  It was stored with the old
  // scale, so it is re-scaled here rather than dropped.  That keeps match()
  // non-empty from the very first calibrated sample, while still guaranteeing no
  // wrongly-scaled entry survives.
  {
    std::lock_guard<std::mutex> guard(lock_);
    if (!history_.empty()) {
      ImuSnapshot seed = history_.back();
      if (measured != 1.0 && measured > 0.0) {
        // The stored stamp was built with the old scale; rebuild it from the raw
        // value using the corrected one.
        seed.timestampUs = tsConfig_.toUs(seed.timestampRaw);
      }
      history_.clear();
      history_.push_back(seed);
    }
  }

  std::printf("imu: timestamp scale calibrated to %s\n", tsConfig_.describe().c_str());
  std::fflush(stdout);
}

void ImuSource::run() {
  while (!stop_.load()) {
    std::string error;
    if (!port_.open(cfg_.imuPort, cfg_.baud, &error)) {
      if (status_ != nullptr) {
        status_->state = State::Offline;
        status_->detail = error;
      }
      std::printf("imu: %s\n", error.c_str());
      std::fflush(stdout);
      // Back off before retrying so a missing port cannot spin the CPU.
      for (int i = 0; i < 20 && !stop_.load(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
      }
      continue;
    }

    std::printf("imu: opened %s at %d\n", cfg_.imuPort.c_str(), cfg_.baud);
    std::fflush(stdout);
    if (status_ != nullptr) {
      status_->detail.clear();
      status_->state = State::Connecting;
    }

    parser_ = PacketParser();
    std::vector<uint8_t> buffer(static_cast<size_t>(cfg_.readSize > 0 ? cfg_.readSize : 4096));
    std::vector<ImuGroup> groups;

    while (!stop_.load() && port_.isOpen()) {
      // Read only what has ALREADY arrived.  read(4096) waits for the buffer to
      // fill or the timeout to expire, and the CDC link only carries ~8 kB/s
      // (401 Hz x 20 B), so every call blocked for the full timeout and the
      // samples reached the UI in ~100 ms chunks.
      const size_t waiting = port_.bytesAvailable();
      const size_t want = waiting > 0 ? std::min(waiting, buffer.size()) : size_t{1};
      const size_t got = port_.read(buffer.data(), want);
      if (got == 0) continue;

      groups.clear();
      parser_.feed(buffer.data(), got, &groups);
      bytesReceived_.store(bytesReceived_.load() + static_cast<long long>(got));
      packetsParsed_.store(parser_.packets());
      crcErrors_.store(parser_.crcErrors());
      for (const ImuGroup& group : groups) handleSample(group);
    }

    port_.close();
    if (stop_.load()) break;
    if (status_ != nullptr) {
      status_->state = State::Offline;
      if (status_->detail.empty()) status_->detail = "serial link closed";
    }
    for (int i = 0; i < 20 && !stop_.load(); ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
  }
}

void ImuSource::handleSample(const ImuGroup& group) {
  const double arrival = monotonicSeconds();
  calibrateTimestampScale(group.timestampRaw, arrival);

  double accG[3];
  double gyroDps[3];
  for (int i = 0; i < 3; ++i) {
    accG[i] = static_cast<double>(group.acc[i]) / accLsb_ - calibration_.accG[i];
    gyroDps[i] = static_cast<double>(group.gyro[i]) / gyroLsb_ - calibration_.gyroDps[i];
  }
  if (invertAxis_ >= 0) {
    accG[invertAxis_] = -accG[invertAxis_];
    gyroDps[invertAxis_] = -gyroDps[invertAxis_];
  }

  ImuSnapshot snapshot;
  snapshot.timestampRaw = group.timestampRaw;
  snapshot.timestampUs = timestampUsOf(group.timestampRaw);
  snapshot.seq = frames_.load() + 1;
  for (int i = 0; i < 3; ++i) {
    snapshot.accG[i] = accG[i];
    snapshot.gyroDps[i] = gyroDps[i];
  }

  if (ahrs_ != nullptr) {
    const double gyroRad[3] = {gyroDps[0] * kPi / 180.0, gyroDps[1] * kPi / 180.0,
                               gyroDps[2] * kPi / 180.0};
    ahrs_->update(group.timestampRaw, gyroRad, accG);
    // The panel draws the wireframe from `quat`, so the display correction must
    // land in the quaternion, not only in the Euler text.
    //
    // applyMount() applies the INSTALLATION offset (a rotation about the vertical)
    // and mirrorQuat() applies the sign flips.  Order matters: the offset decides
    // which axis is which, the flips only negate angles afterwards.  Doing the
    // flips first would negate the wrong axes whenever the offset swaps them.
    Quat quat = applyMount(ahrs_->quaternion(), cfg_.imuMountRotDeg);
    quat = mirrorQuat(quat, cfg_.flipX(), cfg_.flipY(), cfg_.flipZ());
    snapshot.quat = quat;
    snapshot.attitude = quatToEulerDeg(quat);
  } else {
    snapshot.quat = Quat{1.0, 0.0, 0.0, 0.0};
    snapshot.attitude = Euler{};
  }

  {
    std::lock_guard<std::mutex> guard(lock_);
    latest_ = snapshot;
    hasLatest_ = true;
    addHistoryLocked(snapshot);
  }

  const double pts = snapshot.timestampUs;
  if (prevPtsUs_ > 0.0 && pts > prevPtsUs_) {
    const double d = pts - prevPtsUs_;
    // BMI088 reports ~2.5 ms; accept 0.2..200 ms so a driver restart cannot pin
    // the rate at 1 fps.
    if (d >= 200.0 && d <= 200000.0) {
      ptsDeltas_.push_back(d);
      while (ptsDeltas_.size() > 64) ptsDeltas_.pop_front();
    }
  }
  prevPtsUs_ = pts;

  if (ptsDeltas_.size() >= 16) {
    std::vector<double> ordered(ptsDeltas_.begin(), ptsDeltas_.end());
    std::sort(ordered.begin(), ordered.end());
    const double med = ordered[ordered.size() / 2];
    const double hz = med > 0.0 ? 1000000.0 / med : 0.0;
    fps_.store(hz);
    estimateSampleHz_.store(hz);
    // Same drop detection as the video sources: a steady median cannot reveal a
    // burst of lost samples on its own.
    const double limit = med * kDropAlertRatio;
    int gaps = 0;
    for (double d : ptsDeltas_) {
      if (d > limit) ++gaps;
    }
    dropPct_.store(gaps >= kDropAlertMin
                       ? 100.0 * static_cast<double>(gaps) / static_cast<double>(ptsDeltas_.size())
                       : 0.0);
  }

  const long long count = frames_.load() + 1;
  frames_.store(count);
  const double now = monotonicSeconds();
  lastOk_.store(now);
  if (status_ != nullptr) {
    status_->state = State::Ok;
    status_->detail.clear();
    status_->lastUpdate = now;
    status_->frames = count;
  }
}

// Blocking diagnostic used by --imu-probe.  Deliberately independent of the
// reader thread so the report describes exactly what arrived, with no UI loop in
// between.
std::string ImuSource::probeRead(int seconds) {
  std::ostringstream out;
  out << "imu probe: port=" << cfg_.imuPort << " baud=" << cfg_.baud
      << " device=" << cfg_.imuDevice << " duration=" << seconds << "s\n";
  out << "imu probe: timestamp map: " << tsConfig_.describe() << "\n";

  SerialPort port;
  std::string error;
  if (!port.open(cfg_.imuPort, cfg_.baud, &error)) {
    out << "imu probe: cannot open the port: " << error << "\n";
    out << "  -> check --imu-port; run --list-com-ports to see what exists\n";
    return out.str();
  }

  PacketParser parser;
  std::vector<uint8_t> buffer(static_cast<size_t>(cfg_.readSize > 0 ? cfg_.readSize : 4096));
  std::vector<ImuGroup> groups;
  long long bytes = 0;
  long long samples = 0;
  long long reported = 0;

  const double deadline = monotonicSeconds() + seconds;
  const double startedAt = monotonicSeconds();
  // Rate is measured against the LOCAL clock, not the device timestamps.
  //
  // The board's BMI088 reports MICROSECONDS, while the ported bmi088/i2c default
  // assumes NANOSECONDS.  Dividing the timestamp span by the wrong unit printed
  // "399574 Hz" for a 400 Hz sensor.  Counting real samples over real elapsed
  // time is unit-free and cannot be fooled that way.
  double firstTimestampS = 0.0;
  double lastTimestampS = 0.0;

  while (monotonicSeconds() < deadline) {
    const size_t waiting = port.bytesAvailable();
    const size_t want = waiting > 0 ? std::min(waiting, buffer.size()) : size_t{1};
    const size_t got = port.read(buffer.data(), want);
    if (got == 0) continue;
    bytes += static_cast<long long>(got);

    groups.clear();
    parser.feed(buffer.data(), got, &groups);
    for (const ImuGroup& group : groups) {
      if (samples == 0) firstTimestampS = tsConfig_.toUs(group.timestampRaw) / 1e6;
      lastTimestampS = tsConfig_.toUs(group.timestampRaw) / 1e6;
      ++samples;

      // Print the first few records converted to physical units.  These numbers
      // tell an operator immediately whether the scale factors and the axis
      // mapping are right: at rest |acc| must be ~1.000 g.
      if (reported < 5) {
        ++reported;
        const double ax = static_cast<double>(group.acc[0]) / accLsb_ - calibration_.accG[0];
        const double ay = static_cast<double>(group.acc[1]) / accLsb_ - calibration_.accG[1];
        const double az = static_cast<double>(group.acc[2]) / accLsb_ - calibration_.accG[2];
        const double gx = static_cast<double>(group.gyro[0]) / gyroLsb_ - calibration_.gyroDps[0];
        const double gy = static_cast<double>(group.gyro[1]) / gyroLsb_ - calibration_.gyroDps[1];
        const double gz = static_cast<double>(group.gyro[2]) / gyroLsb_ - calibration_.gyroDps[2];
        const double norm = std::sqrt(ax * ax + ay * ay + az * az);
        char line[320];
        std::snprintf(line, sizeof(line),
                      "  raw ts=%-12llu acc=[%6d %6d %6d] gyr=[%6d %6d %6d]  "
                      "-> ts=%.6fs acc=[%.3f %.3f %.3f]g |a|=%.3f gyr=[%.2f %.2f %.2f]dps\n",
                      static_cast<unsigned long long>(group.timestampRaw), group.acc[0],
                      group.acc[1], group.acc[2], group.gyro[0], group.gyro[1], group.gyro[2],
                      tsConfig_.toUs(group.timestampRaw) / 1e6, ax, ay, az, norm, gx, gy, gz);
        out << line;
      }
    }
  }
  port.close();

  const double elapsed = monotonicSeconds() - startedAt;
  char summary[512];
  // Local-clock rate: samples per real second.
  const double measuredHz = elapsed > 0.1 ? static_cast<double>(samples) / elapsed : 0.0;
  // Device-timestamp rate, reported separately so a wrong --imu-ts-scale is
  // visible instead of silently confusing the main number.
  const double stampSpan = lastTimestampS - firstTimestampS;
  const double stampHz =
      stampSpan > 0.0 && samples > 1 ? static_cast<double>(samples - 1) / stampSpan : 0.0;
  std::snprintf(summary, sizeof(summary),
                "imu probe: bytes=%lld packets=%lld samples=%lld crc_errors=%lld "
                "format_errors=%lld measured=%.1f Hz (wall clock, device stamps imply %.1f Hz)\n",
                bytes, parser.packets(), samples, parser.crcErrors(), parser.formatErrors(),
                measuredHz, stampHz);
  out << summary;

  if (bytes == 0) {
    out << "  -> no bytes arrived: wrong COM port, or the board is not streaming\n";
  } else if (samples == 0) {
    out << "  -> bytes arrived but no valid packet: check --imu-device (bmi088/scs3302), "
           "and whether the payload length is 20 bytes per record\n";
  } else if (measuredHz < 1.0) {
    out << "  -> samples arrive far too slowly: the serial link may be losing data\n";
  } else if (stampHz > 0.0 && std::fabs(stampHz - measuredHz) > measuredHz * 0.5) {
    out << "  -> device timestamps disagree with the wall clock by >50%: pass "
           "--imu-ts-scale to correct the timestamp map.  This does NOT affect the "
           "displayed fps, which is measured against the wall clock.\n";
  }
  return out.str();
}

}  // namespace da
