// IMU acquisition thread: serial read + packet parse + AHRS + PTS history.
//
// Ported from ImuSource in python_ref/DigiAcq_client.py.  The sample rate is
// measured HERE, where every sample arrives, not in the UI loop: sampling the
// newest PTS from the UI measured the loop cadence instead (60 Hz -> 66.5 / 33.2
// fps) because ~6.7 IMU samples land between two UI frames.
#pragma once

#include <atomic>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "ahrs.h"
#include "app_config.h"
#include "constants.h"
#include "imu_packet.h"
#include "imu_timestamp.h"
#include "quat.h"
#include "serial_port.h"

namespace da {

struct ImuSnapshot {
  uint64_t timestampRaw = 0;
  double timestampUs = 0.0;
  double accG[3] = {0.0, 0.0, 0.0};
  double gyroDps[3] = {0.0, 0.0, 0.0};
  Euler attitude;
  Quat quat;
  long long seq = 0;
};

struct BiasCalibration {
  double accG[3] = {0.0, 0.0, 0.0};
  double gyroDps[3] = {0.0, 0.0, 0.0};
};

// Parses the JSON written by `imu_acm_receiver.py --calibrate-seconds`.
// Accepts the same shape:
//   {"version":1,"acc_bias_g":[x,y,z],"gyro_bias_dps":[x,y,z]}
bool loadCalibration(const std::string& path, BiasCalibration* out, std::string* error);

class ImuSource {
 public:
  ImuSource(const Config& cfg, SourceStatus* status);
  ~ImuSource();

  ImuSource(const ImuSource&) = delete;
  ImuSource& operator=(const ImuSource&) = delete;

  // Resolves the calibration file (next to the executable as a fallback) and
  // creates the AHRS.  Call before start().
  void prepare(const std::string& executableDir);

  void start();
  void stop();

  // Newest raw sample, or nullptr before the first one.
  bool snapshot(ImuSnapshot* out) const;

  // Copies every buffered sample, oldest first.
  //
  // Used by --imu-axis-probe, which needs the whole recent history to correlate the
  // raw gyro against the rate of change of the displayed angles.  A single newest
  // sample cannot do that: the display correction is a rotation of the frame, so the
  // relationship only shows up across a sequence of samples.
  void historyCopy(std::deque<ImuSnapshot>* out) const;

  // Nearest sample to a colour PTS.  Returns false when nothing is within
  // `maxDeltaUs`; `deltaUs` is still reported so the status bar can show it.
  bool match(double targetUs, double maxDeltaUs, ImuSnapshot* out, double* deltaUs) const;

  double fps() const { return fps_; }
  double dropPct() const { return dropPct_; }
  long long frames() const { return frames_; }
  double lastOk() const { return lastOk_; }
  bool calibrationMissing() const { return calibrationMissing_; }
  bool calibrationSkipped() const { return calibrationSkipped_; }
  const std::string& calibrationPath() const { return calibrationPath_; }

  // Prints the missing-calibration warning.  Called once from prepare() so it
  // appears immediately, then repeated by the UI loop because a single line at
  // start-up scrolls away among the frame logs.
  void printCalibrationWarning() const;

  // Absolute path to pass to --calibration-file, so the printed command works
  // verbatim (the calibration script resolves relative paths against its own
  // directory, not the caller's).
  std::string calibrationFilePath() const;

  // Blocking diagnostic: opens the port, reads for `seconds`, and returns a
  // human-readable report (bytes received, packets, CRC errors, sample rate and
  // the first samples converted to physical units).  Used by --imu-probe.
  std::string probeRead(int seconds);

  // Raw counters, exposed for diagnostics.
  long long packetsParsed() const { return packetsParsed_; }
  long long crcErrors() const { return crcErrors_; }
  long long bytesReceived() const { return bytesReceived_; }
  double estimateSampleHz() const { return estimateSampleHz_; }

  // Number of samples currently available for nearest-neighbour matching.
  //
  // Zero means the matcher has nothing to work with - the port is still opening,
  // the timestamp scale is still being calibrated, or the stream is stalled.
  // The caller uses this to tell "not ready yet" apart from "a real match
  // failure", which look identical from a bare `match() == false`.
  size_t historySize() const;

  // True once the timestamp scale has been measured (or was given explicitly).
  //
  // Before that point every sample in the history is stamped with a provisional
  // scale, so a nearest-neighbour search against a colour frame is comparing two
  // different time bases - it can never succeed, and reporting that as
  // "NO MATCH" implied the sensors were misaligned when they simply were not
  // ready yet.
  bool scaleReady() const { return tsConfig_.hasExplicitScale() || scaleCalibrated_; }

 private:
  void run();
  void handleSample(const ImuGroup& group);
  double timestampUsOf(uint64_t rawNs) const;

  // Measures the timestamp scale from the raw stream.
  //
  // The driver's unit is not documented anywhere reliable (this board's BMI088
  // reports MICROSECONDS while the Python defaults assume NANOSECONDS), and a
  // wrong assumption made every IMU PTS 1000x too small - the attitude panel
  // showed "pts=977ms" next to colour's "pts=976772ms", and the colour/IMU match
  // could never succeed.
  //
  // The scale is measured by comparing the raw timestamp span against the LOCAL
  // monotonic clock, then snapped to the exact ratio a real driver uses.
  // Three independent windows are averaged by median so one burst or stall
  // cannot lock in a wrong scale.  Unit-free, so it works for any sensor.
  void calibrateTimestampScale(uint64_t rawtimestampRaw, double arrivalSeconds);
  // Written by the reader thread, read by the UI thread via scaleReady().
  // std::atomic because a plain bool here is a data race even though the write
  // happens once.
  std::atomic<bool> scaleCalibrated_{false};

  const Config& cfg_;
  SourceStatus* status_;
  ImuTimestampConfig tsConfig_;
  BiasCalibration calibration_;
  bool calibrationMissing_ = false;
  bool calibrationSkipped_ = false;
  std::string calibrationPath_;
  // Directory the viewer runs from, remembered by prepare() so a relative
  // calibration filename can be printed as an absolute path.
  std::string baseDir_;
  std::string calibrationLoadError_;
  double accLsb_ = 10920.0;
  double gyroLsb_ = 16.384;
  double sampleHz_ = 100.0;
  int invertAxis_ = -1;

  std::unique_ptr<Ahrs> ahrs_;
  SerialPort port_;
  PacketParser parser_;

  mutable std::mutex lock_;
  ImuSnapshot latest_;
  bool hasLatest_ = false;
  // Snapshots themselves live in the history, not just their sequence numbers.
  // The Python build stored the snapshot object in TimedSample.payload; storing
  // only a seq here made match() hand back the NEWEST sample instead of the one
  // nearest the colour PTS, which is the exact misalignment this history exists
  // to prevent.
  std::deque<ImuSnapshot> history_;
  double historyUs_ = 3000000.0;
  // A driver may repeat a tick or step backwards (FIFO flush, counter wrap).
  // Such samples are inserted in order instead of being rejected, otherwise the
  // window freezes and colour/IMU matching stops for good.
  void addHistoryLocked(const ImuSnapshot& snapshot);

  std::atomic<bool> stop_{false};
  std::thread thread_;

  std::atomic<long long> frames_{0};
  std::atomic<double> lastOk_{0.0};
  std::atomic<double> fps_{0.0};
  std::atomic<double> dropPct_{0.0};

  // Rate estimation state (owned by the reader thread).
  double prevPtsUs_ = 0.0;
  std::deque<double> ptsDeltas_;

  // Independent calibration windows.  Each finishes with its own ratio estimate;
  // the median decides the scale.
  //
  // A single 200-sample window was not enough: the ratio's "real time" half is a
  // host wall-clock ARRIVAL time and the CDC link delivers in bursts, so one
  // window routinely landed 10-15% off.  A run that measured 0.877 against a
  // true 1.0 locked that value in permanently and every colour/IMU match then
  // failed.  Three windows with a median are far more stable than any single
  // longer window, because one stalled read can no longer poison the result.
  std::vector<double> calibEstimates_;
  uint64_t windowFirstRaw_ = 0;
  double windowFirstArrival_ = 0.0;
  int windowSamples_ = 0;

  // Diagnostics counters (updated by the reader thread, read by --imu-probe).
  std::atomic<long long> packetsParsed_{0};
  std::atomic<long long> crcErrors_{0};
  std::atomic<long long> bytesReceived_{0};
  std::atomic<double> estimateSampleHz_{0.0};
};

}  // namespace da
