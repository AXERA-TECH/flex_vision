// Media Foundation UVC capture, replacing the FFmpeg subprocess pipeline.
//
// What the Python version did and why each detail is kept:
//
//   * The colour channel must deliver NATIVE MJPEG bytes.  With the default
//     processing enabled MF inserts a decoder and hands back RGB, which loses
//     the APP15 AXTS segment the whole PTS path depends on.
//     -> MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING = FALSE
//        MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING = FALSE
//        and request MFVideoFormat_MJPG explicitly.
//
//   * The depth channel must deliver NATIVE YUY2 (CONVERT_RGB equivalent = off),
//     because the RVLD payload is smuggled inside the raw frame bytes.
//
//   * A UVC stream that hit MF_E_END_OF_STREAM never recovers on its own, and
//     each failed ReadSample blocks for up to ~10 s.  The Python worker
//     therefore reopened on the FIRST failure instead of waiting for elapsed
//     time.  Same rule here.
//
// The readers live on their own threads and push whole frames into small
// drop-oldest queues, so the UI never blocks on a device read.
//
// DIAGNOSTICS (added after "opened but always black"): every failure path now
// records a human-readable reason in CaptureStats::detail, the format MF
// actually agreed to is read back and verified, and each delivered sample's
// size and first bytes are recorded.  `listVideoDevices()` dumps every native
// mode of every device, which is the C++ counterpart of
// `uvc_depth_receiver.py --probe-indices`.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace da {

// One raw sample delivered by a capture thread.
struct RawSample {
  std::vector<uint8_t> bytes;
  long long seq = 0;
  double arrival = 0.0;  // monotonic seconds
};

// A native (unconverted) format advertised by a UVC device.
struct NativeMode {
  std::string subtype;  // "MJPG", "YUY2", "NV12", or a hex GUID for the rest
  unsigned width = 0;
  unsigned height = 0;
  double fps = 0.0;
  unsigned bitDepth = 0;
};

// Everything one enumerated video device advertises.
struct DeviceListing {
  std::string name;
  std::string symbolicLink;
  std::vector<NativeMode> modes;
  // Diagnostics for the empty-modes case: they distinguish "device not
  // activatable" (readerHr) from "no video types" (firstTypeHr).
  long readerHr = 0;
  long firstTypeHr = 0;
};

// Which UVC function to open, identified by resolution rather than by index.
// The device index is not stable: a laptop webcam occupies index 0 and pushes
// the board down, so a hard-coded index silently opened the wrong camera.
struct DeviceSpec {
  unsigned width = 0;   // expected native width (fingerprint); 0 = ignore
  unsigned height = 0;  // expected native height; 0 = ignore
  const char* subtypeName = "MJPG";  // "MJPG" or "YUY2"
  int fallbackIndex = 0;
  // Friendly-name substring used when the resolution fingerprint does not
  // match.  The board enumerates as "UVC Camera" on Windows - the same name
  // the Python build handed to FFmpeg's dshow input.  Empty = skip this step.
  std::string preferredName;
  // false = trust fallbackIndex, never probe the fingerprint.
  bool autoDetect = true;
  std::string label;
};

// The format MF actually agreed to, read back after SetCurrentMediaType.
// MF is free to substitute a different subtype when processing is enabled, so
// the requested format and the effective one must not be assumed equal.
struct NegotiatedFormat {
  bool valid = false;
  std::string subtype;
  unsigned width = 0;
  unsigned height = 0;
  double fps = 0.0;
  unsigned bitDepth = 0;
  // True when the effective subtype differs from the requested one - the
  // condition that silently breaks APP15/RVLD parsing.
  bool substituted = false;
  std::string requestedSubtype;
};

struct CaptureStats {
  long long ok = 0;
  long long fail = 0;
  long long consecutiveFail = 0;
  double lastUpdate = 0.0;
  int reopenCount = 0;
  std::string detail;
  // Last delivered sample, for diagnostics.
  size_t lastSize = 0;
  long long lastSeq = 0;
  std::string lastHex;  // first 8 bytes, hex
};

// Lists every video capture device with all of its native media types.
// The first thing to check when the viewer shows no picture.
std::vector<DeviceListing> listVideoDevices();

// Formats a device listing as human-readable text (one block per device).
std::string formatDeviceListings(const std::vector<DeviceListing>& devices);

// Returns "MJPG"/"YUY2"/... for a known subtype GUID, else a hex GUID.
std::string subtypeToString(const std::string& guidBytes);

class MfCapture {
 public:
  // `historySize` > 0 enables the frame history used by --sync pts (the Python
  // build used 8 for depth).  0 keeps only the newest sample, which is what
  // --sync off needs.
  explicit MfCapture(DeviceSpec spec, size_t historySize = 0);
  ~MfCapture();

  MfCapture(const MfCapture&) = delete;
  MfCapture& operator=(const MfCapture&) = delete;

  // Opens the device.  Selection order:
  //   1. native mode matching the resolution fingerprint (autoDetect only)
  //   2. device whose friendly name contains preferredName (autoDetect only)
  //   3. fallbackIndex into the MF enumeration
  // Fills `error` with the available device list when nothing usable is found,
  // so a wrong index is immediately visible instead of silently black.
  bool open(std::string* error);

  void start();
  void stop();

  // Pulls every buffered sample (up to `maxCount`, oldest first) into `out` and
  // removes it from the queue.
  size_t drain(std::vector<RawSample>* out, size_t maxCount);

  // Returns the newest sample when it is newer than `lastSeq`.
  bool latestAfter(long long lastSeq, RawSample* out) const;

  // Thread-safe snapshots: the capture thread updates these concurrently.
  CaptureStats stats() const;

  // Asks the capture thread to rebuild the Media Foundation reader.
  //
  // ReadSample() can block forever on a UVC device that silently stops emitting
  // frames.  Nothing in the HRESULT path reports that: stats.fail and reopenCount
  // both stay 0 while the queue stops growing.  The viewer's watchdog calls this
  // when secondsSinceLastFrame() exceeds its threshold.
  void forceReopen();

  // Second half of a rescue.  Returns true when the stream is healthy again.
  //
  // forceReopen() only STARTS a rescue (interrupt the pending read and remember
  // the frame count); this finishes it on a later UI round.  Splitting it keeps the
  // caller non-blocking, which matters because the caller is the UI thread.
  //
  // Call it every UI round while forceReopen() has been issued.
  bool pollReopen();

  // Seconds since the last frame arrived, or -1 before the first one.  Measured
  // against the monotonic clock, so it keeps growing while a read is wedged.
  double secondsSinceLastFrame() const;
  NegotiatedFormat negotiated() const;
  std::string deviceName() const;
  int deviceIndex() const;
  bool historyEnabled() const { return historySize_ > 0; }

  // Blocking diagnostic helper: reads up to `count` samples and reports what
  // arrived.  Used by the --probe mode; not used by the viewer.
  std::string probeRead(int count, double timeoutSeconds);

 private:
  struct Impl;

  DeviceSpec spec_;
  size_t historySize_ = 0;
  // shared_ptr, not unique_ptr: forceReopen() can DETACH a reader thread that is
  // wedged inside ReadSample().  Such a thread may outlive this object, so the
  // thread body captures its own reference to the shared state rather than
  // touching `this`.  See forceReopen() in mf_capture.cpp.
  std::shared_ptr<Impl> impl_;
};

}  // namespace da
