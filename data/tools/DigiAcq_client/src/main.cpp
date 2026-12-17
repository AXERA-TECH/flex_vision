// Entry point and UI loop.
//
// Structure follows main() in python_ref/DigiAcq_client.py step by step; the
// comments name the Python function each block corresponds to, because the
// Python implementation is the tested reference and every behavioural quirk in
// it exists for a reason documented there.
//
// Deliberate differences from the Python build (all documented in
// CPP_REWRITE_GUIDE.md):
//   * No FFmpeg subprocess: colour and depth both come from Media Foundation.
//   * Colour decode runs at 1/4 scale (IMREAD_REDUCED_COLOR_4) so a 6.22 MP
//     frame costs 0.39 MP, which is what makes 30 fps reachable on the target
//     machine.
//   * The canvas is reused instead of reallocated every frame.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <opencv2/highgui.hpp>
#include <opencv2/imgproc.hpp>

#include "app_config.h"
#include "canvas.h"
#include "constants.h"
#include "depth_carrier.h"
#include "depth_vis.h"
#include "imu_source.h"
#include "jpeg_decode.h"
#include "jpeg_meta.h"
#include "layout.h"
#include "mf_capture.h"
#include "overlay.h"
#include "pts_pairing.h"
#include "serial_port.h"
#include "source_status.h"
#include "status_bar.h"

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#endif

namespace {

using namespace da;

// Defined further down, but the diagnostic probes below need it.  Declared here
// so a probe can live above the viewer code instead of after it.
std::string executableDirectory();

// --pts-probe: dump the colour AXTS fields and the depth timestamp side by side,
// WITHOUT any pairing, so the real relationship between the three clocks is
// visible.
//
// Why this exists: the viewer's status bar only ever shows the numbers it chose
// to pair, which hides what the board actually stamped.  This prints, per frame:
//   canvas pts  (AXTS timestamp_us)   - the 6-camera mosaic time
//   stereo pts  (AXTS stereo_pts_us)  - the eye-pair time, ver 2 only
//   depth  pts  (RVLD timestamp_ns)   - the depth capture time
// The three deltas are printed as well, because the question "should the stereo
// eye-pair time track depth, or should depth track the mosaic?" cannot be
// answered from the paired values alone.
int runPtsProbe(const Config& cfg, int seconds) {
  DeviceSpec colorSpec;
  colorSpec.width = kBoardColorW;
  colorSpec.height = kBoardColorH;
  colorSpec.subtypeName = "MJPG";
  colorSpec.fallbackIndex = cfg.colorIndex;
  colorSpec.preferredName = cfg.colorDevice;
  colorSpec.autoDetect = cfg.colorIndexAuto;
  colorSpec.label = "colour";

  DeviceSpec depthSpec;
  depthSpec.width = kBoardDepthW;
  depthSpec.height = kBoardDepthH;
  depthSpec.subtypeName = "YUY2";
  depthSpec.fallbackIndex = cfg.depthIndex;
  depthSpec.autoDetect = cfg.depthIndexAuto;
  depthSpec.label = "depth";

  MfCapture color(colorSpec, 64);
  MfCapture depth(depthSpec, 64);
  std::string error;
  if (!color.open(&error)) {
    std::printf("pts-probe: colour open failed: %s\n", error.c_str());
    return 0;
  }
  if (!depth.open(&error)) {
    std::printf("pts-probe: depth open failed: %s\n", error.c_str());
    return 0;
  }
  color.start();
  depth.start();

  std::printf("pts-probe: collecting for %d s (no pairing logic applied)\n", seconds);
  if (cfg.ptsProbeRaw) {
    // Raw mode: one record per sample, carrying the ARRIVAL time as well as the
    // board stamp.  The aligned table below cannot answer "which depth map
    // belongs to this mosaic" because it compares each mosaic against whatever
    // depth happened to be newest at that instant - and depth arrives several
    // frames later than the mosaic it describes, so that comparison measures the
    // pipeline lag, not the stamping relationship.  With the arrival column the
    // caller can pair by TIMESTAMP (nearest stamp) and so measure the stamping
    // relationship on its own.
    //
    // The trailing counters answer a DIFFERENT question that timestamps alone
    // cannot: whether the mosaic content and the depth content come from the
    // same capture.  A constant stamp offset is ambiguous - it could be a 3
    // frame content offset, or a 3-frame delay baked into one of the stamps.
    // If the board's own frame counters advance by the same amount as the
    // stamps, the offset is real content skew; if they do not, the stamps carry
    // a fixed pipeline delay.
    std::printf("#C seq arrival canvas stereo axts_seq\n");
    std::printf("#D seq arrival depth rvld_frameseq(-1=absent)\n");
  } else {
    std::printf("%7s %14s %14s %14s %12s %12s %13s\n", "frame", "canvas_us", "stereo_us",
                "depth_us", "cvs-stereo", "cvs-depth", "stereo-depth");
  }
  std::fflush(stdout);

  std::vector<RawSample> colorSamples;
  std::vector<RawSample> depthSamples;
  long long frame = 0;
  // Newest depth stamp seen so far.  Tracked outside the colour loop because the
  // two channels arrive independently: reading the depth buffer only while a
  // colour frame was being printed left the depth columns empty most of the time.
  uint64_t newestDepthUs = 0;
  bool haveDepth = false;
  const double deadline = monotonicSeconds() + seconds;
  while (monotonicSeconds() < deadline) {
    colorSamples.clear();
    depthSamples.clear();
    color.drain(&colorSamples, 64);
    depth.drain(&depthSamples, 64);

    // Advance the depth reference first so the colour lines below always compare
    // against the freshest depth stamp available.
    for (const RawSample& ds : depthSamples) {
      size_t offset = 0;
      const std::optional<DepthMeta> dm =
          parseDepthHeader(ds.bytes.data(), ds.bytes.size(), &offset);
      if (dm.has_value() && dm->hasTimestamp) {
        newestDepthUs = dm->timestampUs;
        haveDepth = true;
        if (cfg.ptsProbeRaw) {
          std::printf("D %lld %.6f %llu %lld\n", ds.seq, ds.arrival,
                      static_cast<unsigned long long>(newestDepthUs),
                      dm->hasFrameSeq ? static_cast<long long>(dm->frameSeq) : -1LL);
        }
      }
    }

    for (const RawSample& sample : colorSamples) {
      const std::optional<ColorMeta> meta =
          parseColorMeta(sample.bytes.data(), sample.bytes.size());
      if (!meta.has_value()) {
        std::printf("%7lld %14s\n", ++frame, "no AXTS in JPEG");
        continue;
      }
      ++frame;
      if (cfg.ptsProbeRaw) {
        std::printf("C %lld %.6f %llu %llu %u\n", sample.seq, sample.arrival,
                    static_cast<unsigned long long>(meta->timestampUs),
                    static_cast<unsigned long long>(meta->stereoPtsUs),
                    static_cast<unsigned>(meta->sequence));
        std::fflush(stdout);
        continue;
      }
      std::printf("%7lld %14llu", frame,
                  static_cast<unsigned long long>(meta->timestampUs));
      if (meta->version == 2) {
        std::printf(" %14llu", static_cast<unsigned long long>(meta->stereoPtsUs));
      } else {
        std::printf(" %14s", "-");
      }
      if (haveDepth) {
        const long long canvas = static_cast<long long>(meta->timestampUs);
        const long long depthv = static_cast<long long>(newestDepthUs);
        std::printf(" %14lld %12lld %12lld", depthv, canvas - depthv,
                    static_cast<long long>(meta->stereoPtsUs) - depthv);
        if (meta->version == 2) {
          std::printf(" %13lld", canvas - static_cast<long long>(meta->stereoPtsUs));
        } else {
          std::printf(" %13s", "-");
        }
      }
      std::printf("\n");
      std::fflush(stdout);
    }
  }

  color.stop();
  depth.stop();
  return 0;
}

// --depth-probe: watch the RAW depth stream and report what actually arrives.
//
// Why this exists: when the viewer shows `depth: STALE` the operator has no way
// to tell the four very different causes apart, because the UI collapses them all
// into one state:
//
//   1. the board sends NOTHING          -> no samples at all
//   2. the board sends garbage          -> samples arrive, no RVLD header
//   3. the header parses but is short   -> header OK, declared size > received
//   4. the payload does not decode      -> header OK, decompressor rejects it
//   5. everything parses, frames stop   -> a throughput problem on the board
//
// This probe prints one line per frame with all the evidence needed to pick one,
// plus a summary that states the verdict in words.  It deliberately does NOT pair
// anything and does NOT touch the viewer's state machine, so it can be run while
// the operator changes the board's configuration.
int runDepthProbe(const Config& cfg, int seconds) {
  DeviceSpec spec;
  spec.width = kBoardDepthW;
  spec.height = kBoardDepthH;
  spec.subtypeName = "YUY2";
  spec.fallbackIndex = cfg.depthIndex;
  spec.autoDetect = cfg.depthIndexAuto;
  spec.label = "depth";

  MfCapture capture(spec, 256);
  std::string error;
  if (!capture.open(&error)) {
    std::printf("depth-probe: open failed: %s\n", error.c_str());
    return 0;
  }
  capture.start();

  const NegotiatedFormat format = capture.negotiated();
  std::printf("depth-probe: watching for %d s\n", seconds);
  std::printf("depth-probe: negotiated %s %ux%u @ %.2f fps (expected %s %dx%d)\n",
              format.subtype.c_str(), format.width, format.height, format.fps,
              spec.subtypeName, kBoardDepthW, kBoardDepthH);
  if (format.valid && (format.width != kBoardDepthW || format.height != kBoardDepthH ||
                       format.subtype != "YUY2")) {
    std::printf("depth-probe: WARNING the negotiated format is not what the RVLD parser "
                "expects\n");
  }
  std::printf("%6s %10s %9s %9s %6s %5s %10s %10s %8s %8s %s\n", "frame", "arrival",
              "dt_ms", "bytes", "rvld", "ver", "stamp_ms", "seq", "w x h", "decoded",
              "note");
  std::fflush(stdout);

  // Rolling statistics for the verdict at the end.
  long long frames = 0;
  long long headerOk = 0;
  long long headerBad = 0;
  long long decodedOk = 0;
  long long decodeFail = 0;
  long long truncated = 0;
  long long zeroPayload = 0;
  long long v1Frames = 0;
  double firstArrival = 0.0;
  double lastArrival = 0.0;
  size_t minBytes = SIZE_MAX;
  size_t maxBytes = 0;
  double minStampMs = 0.0;
  double maxStampMs = 0.0;
  bool haveStamp = false;
  double worstGap = 0.0;
  // Distinct stamp deltas: a stream that is not advancing looks identical to one
  // that is, unless the stamps are compared.
  double previousStampMs = 0.0;
  long long stampRepeats = 0;
  long long stampBackwards = 0;
  long long lastFrameSeq = -1;
  long long seqJumps = 0;

  std::vector<RawSample> samples;
  std::vector<uint16_t> depthValues;
  const double deadline = monotonicSeconds() + seconds;
  while (monotonicSeconds() < deadline) {
    samples.clear();
    capture.drain(&samples, 64);
    for (const RawSample& sample : samples) {
      ++frames;
      if (firstArrival == 0.0) firstArrival = sample.arrival;
      const double dtMs = lastArrival > 0.0 ? (sample.arrival - lastArrival) * 1000.0 : 0.0;
      if (dtMs > worstGap) worstGap = dtMs;
      lastArrival = sample.arrival;
      minBytes = std::min(minBytes, sample.bytes.size());
      maxBytes = std::max(maxBytes, sample.bytes.size());

      size_t payloadOffset = 0;
      const std::optional<DepthMeta> header =
          parseDepthHeader(sample.bytes.data(), sample.bytes.size(), &payloadOffset);
      if (!header.has_value()) {
        ++headerBad;
        // Show enough of the first bytes to recognise what the board is actually
        // sending (JPEG? YUY2? a different container?).
        std::printf("%6lld %10.3f %9.1f %9zu %6s %5s %10s %10s %8s %8s  no RVLD header, "
                    "head=",
                    frames, sample.arrival, dtMs, sample.bytes.size(), "BAD", "-", "-", "-",
                    "-", "-");
        const size_t show = std::min<size_t>(16, sample.bytes.size());
        for (size_t i = 0; i < show; ++i) std::printf("%02X ", sample.bytes[i]);
        std::printf("\n");
        std::fflush(stdout);
        continue;
      }
      ++headerOk;
      const DepthMeta& meta = header.value();
      if (meta.version == 1) ++v1Frames;
      if (meta.rvlBytes == 0) ++zeroPayload;

      const double stampMs = meta.hasTimestamp ? static_cast<double>(meta.timestampUs) / 1000.0 : 0.0;
      if (meta.hasTimestamp) {
        if (!haveStamp) {
          haveStamp = true;
          minStampMs = stampMs;
          maxStampMs = stampMs;
        }
        minStampMs = std::min(minStampMs, stampMs);
        maxStampMs = std::max(maxStampMs, stampMs);
        if (previousStampMs > 0.0) {
          if (stampMs == previousStampMs) ++stampRepeats;
          if (stampMs < previousStampMs) ++stampBackwards;
        }
        previousStampMs = stampMs;
      }
      if (meta.hasFrameSeq) {
        if (lastFrameSeq >= 0 && static_cast<long long>(meta.frameSeq) != lastFrameSeq + 1) {
          ++seqJumps;
        }
        lastFrameSeq = static_cast<long long>(meta.frameSeq);
      }

      // Does the payload actually decode?  This is the check that separates "the
      // board is sending something" from "the board is sending something usable".
      depthValues.clear();
      const std::optional<DepthMeta> full =
          parseDepthFrame(sample.bytes.data(), sample.bytes.size(), &depthValues);
      const char* note = "";
      bool ok = false;
      if (payloadOffset + meta.rvlBytes > sample.bytes.size()) {
        ++truncated;
        note = "TRUNCATED (declared size exceeds received bytes)";
      } else if (!full.has_value()) {
        ++decodeFail;
        note = "DECODE FAILED (RVL stream rejected)";
      } else {
        ++decodedOk;
        ok = true;
        // A valid but all-zero map is a real failure mode the "decoded" column
        // would otherwise hide.
        uint16_t lo = 0xFFFF;
        uint16_t hi = 0;
        long long nonZero = 0;
        for (uint16_t v : depthValues) {
          if (v < lo) lo = v;
          if (v > hi) hi = v;
          if (v != 0) ++nonZero;
        }
        if (nonZero == 0) note = "ALL ZERO (decoded but no valid disparity)";
      }

      char stampText[24];
      if (meta.hasTimestamp) {
        std::snprintf(stampText, sizeof(stampText), "%.0f", stampMs);
      } else {
        std::snprintf(stampText, sizeof(stampText), "-");
      }
      char seqText[24];
      if (meta.hasFrameSeq) {
        std::snprintf(seqText, sizeof(seqText), "%u", meta.frameSeq);
      } else {
        std::snprintf(seqText, sizeof(seqText), "-");
      }
      std::printf("%6lld %10.3f %9.1f %9zu %6s %5u %10s %10s %4ux%-4u %8s  %s\n", frames,
                  sample.arrival, dtMs, sample.bytes.size(), ok ? "OK" : "BAD", meta.version,
                  stampText, seqText, meta.width, meta.height, ok ? "yes" : "no", note);
      std::fflush(stdout);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }

  capture.stop();

  const CaptureStats stats = capture.stats();
  const double span = lastArrival > firstArrival ? lastArrival - firstArrival : 0.0;
  std::printf("\n---- depth-probe summary ----\n");
  std::printf("  duration          : %.2f s\n", span);
  std::printf("  frames received   : %lld (capture layer: ok=%lld fail=%lld reopen=%d)\n",
              frames, stats.ok, stats.fail, stats.reopenCount);
  if (span > 0.0) {
    std::printf("  measured rate     : %.2f fps\n",
                static_cast<double>(frames > 1 ? frames - 1 : 0) / span);
  }
  std::printf("  worst arrival gap : %.1f ms\n", worstGap);
  std::printf("  frame size        : %zu .. %zu bytes\n", minBytes == SIZE_MAX ? 0 : minBytes,
              maxBytes);
  std::printf("  RVLD header       : %lld ok, %lld missing/unparsable\n", headerOk, headerBad);
  std::printf("  RVL decode        : %lld ok, %lld rejected, %lld truncated, %lld zero-length "
              "payload\n", decodedOk, decodeFail, truncated, zeroPayload);
  if (v1Frames > 0) {
    std::printf("  version 1 frames  : %lld (no timestamp -> cannot be paired or diagnosed "
                "for skew)\n", v1Frames);
  }
  if (haveStamp) {
    std::printf("  board stamp range : %.0f .. %.0f ms (span %.0f ms)\n", minStampMs,
                maxStampMs, maxStampMs - minStampMs);
    if (stampRepeats > 0 || stampBackwards > 0) {
      std::printf("  stamp anomalies   : %lld repeated, %lld went backwards\n", stampRepeats,
                  stampBackwards);
    }
  }
  if (seqJumps > 0) {
    std::printf("  RVLD seq gaps     : %lld (frames the board skipped)\n", seqJumps);
  }

  // One line the operator can act on.
  std::printf("\n  VERDICT: ");
  if (frames == 0) {
    std::printf("the board sent NOTHING for %d s.\n"
                "    The UVC node opened but produced no frames. Check that the board's\n"
                "    depth pipeline is running, and that no other program holds the device.\n",
                seconds);
  } else if (headerOk == 0) {
    std::printf("frames arrive but none carries an RVLD header.\n"
                "    The negotiated format is probably wrong, or the board is sending a\n"
                "    different container. Check the negotiated line above.\n");
  } else if (truncated > 0) {
    std::printf("%lld of %lld frames are TRUNCATED.\n"
                "    The header is intact but fewer payload bytes arrived than it declares.\n"
                "    This is a transport problem: the board is dropping the tail of the\n"
                "    frame, typically because the USB link cannot sustain the bit rate.\n",
                truncated, headerOk);
  } else if (decodeFail > 0) {
    std::printf("%lld of %lld frames fail to DECOMPRESS.\n"
                "    The payload arrived complete but the RVL bitstream is invalid. That is\n"
                "    a board-side encoder problem, not a host-side parsing problem.\n",
                decodeFail, headerOk);
  } else if (decodedOk > 0) {
    std::printf("the stream is HEALTHY: %lld frames, all decoded.\n", decodedOk);
    if (span > 0.0) {
      const double fps = static_cast<double>(decodedOk) / span;
      if (fps < 28.0) {
        std::printf("    Rate is only %.1f fps though. If the mosaic runs at 30 fps the two\n"
                    "    streams will drift apart about %.1f ms per frame; check the board's\n"
                    "    `UVC depth timing` line for avg_total exceeding 33333us.\n",
                    fps, (30.0 / fps - 1.0) * 33.3);
      }
    }
    if (stampRepeats > 0) {
      std::printf("    %lld repeated timestamps: the board re-stamps the same capture.\n",
                  stampRepeats);
    }
  } else {
    std::printf("frames arrive with a header but no verdict could be reached.\n");
  }
  std::fflush(stdout);
  return 1;
}

// --stream-probe: watch colour, depth and IMU SIMULTANEOUSLY and report whether
// each one keeps arriving.
//
// Why this exists
// ---------------
// The viewer collapses every failure into a per-source state, and the states are
// rendered inside the same window that has frozen.  When the whole picture stops,
// the operator therefore cannot tell:
//
//   * all three stopped together  -> a SHARED cause: USB bandwidth collapse, the
//     board resetting, the host being starved, or the process spending so long per
//     frame that it never drains the capture queues;
//   * depth alone stopped         -> a depth-pipeline problem (see --depth-probe);
//   * colour alone stopped        -> the mosaic encoder or its USB endpoints;
//   * IMU alone stopped           -> the CDC link.
//
// This probe opens all three sources exactly like the viewer does, but it only
// COUNTS arrivals and prints a once-per-second line.  It never decodes, never
// pairs and never touches the UI, so if it also stalls the problem is below the
// viewer (driver/board/host), and if it runs clean then the viewer's own work is
// what starves the streams.
int runStreamProbe(const Config& cfg, int seconds) {
  DeviceSpec colorSpec;
  colorSpec.width = kBoardColorW;
  colorSpec.height = kBoardColorH;
  colorSpec.subtypeName = "MJPG";
  colorSpec.fallbackIndex = cfg.colorIndex;
  colorSpec.preferredName = cfg.colorDevice;
  colorSpec.autoDetect = cfg.colorIndexAuto;
  colorSpec.label = "colour";

  DeviceSpec depthSpec;
  depthSpec.width = kBoardDepthW;
  depthSpec.height = kBoardDepthH;
  depthSpec.subtypeName = "YUY2";
  depthSpec.fallbackIndex = cfg.depthIndex;
  depthSpec.autoDetect = cfg.depthIndexAuto;
  depthSpec.label = "depth";

  MfCapture color(colorSpec, 128);
  MfCapture depth(depthSpec, 128);
  std::string error;
  if (!color.open(&error)) {
    std::printf("stream-probe: colour open failed: %s\n", error.c_str());
    return 0;
  }
  if (!depth.open(&error)) {
    std::printf("stream-probe: depth open failed: %s\n", error.c_str());
    color.stop();
    return 0;
  }
  color.start();
  depth.start();

  std::unique_ptr<ImuSource> imu;
  if (cfg.imuEnabled()) {
    SourceStatus imuStatus{"IMU"};
    imu.reset(new ImuSource(cfg, &imuStatus));
    imu->prepare(executableDirectory());
    imu->start();
  }

  std::printf("stream-probe: watching colour + depth");
  if (imu) std::printf(" + IMU");
  std::printf(" for %d s\n", seconds);
  std::printf("%5s %7s %8s %7s %8s %8s %8s %8s %8s %8s\n", "sec", "col", "colgap",
              "dep", "depgap", "imu", "imugap", "col_tot", "dep_tot", "worst");
  std::printf("%5s %7s %8s %7s %8s %8s %8s %8s %8s %8s\n", "", "/s", "ms", "/s", "ms",
              "tot", "ms", "", "", "ms");
  std::fflush(stdout);

  std::vector<RawSample> colorSamples;
  std::vector<RawSample> depthSamples;
  long long colorTotal = 0;
  long long depthTotal = 0;
  long long colorGrand = 0;
  long long depthGrand = 0;
  double colorLast = 0.0;
  double depthLast = 0.0;
  double colorWorst = 0.0;
  double depthWorst = 0.0;
  double worstBoth = 0.0;
  long long imuLastFrames = 0;
  long long imuTotal = 0;
  double imuWorst = 0.0;
  double imuLastChange = 0.0;

  const double start = monotonicSeconds();
  double nextReport = start + 1.0;
  int second = 0;

  while (true) {
    const double now = monotonicSeconds();
    if (now - start >= seconds) break;

    colorSamples.clear();
    depthSamples.clear();
    color.drain(&colorSamples, 256);
    depth.drain(&depthSamples, 256);

    for (const RawSample& sample : colorSamples) {
      if (colorLast > 0.0) colorWorst = std::max(colorWorst, sample.arrival - colorLast);
      colorLast = sample.arrival;
      ++colorTotal;
      ++colorGrand;
    }
    for (const RawSample& sample : depthSamples) {
      if (depthLast > 0.0) depthWorst = std::max(depthWorst, sample.arrival - depthLast);
      depthLast = sample.arrival;
      ++depthTotal;
      ++depthGrand;
    }

    if (imu) {
      const long long frames = imu->frames();
      if (frames != imuLastFrames) {
        imuTotal = frames;
        imuLastFrames = frames;
        imuLastChange = now;
      } else if (imuLastChange > 0.0) {
        imuWorst = std::max(imuWorst, now - imuLastChange);
      }
    }

    if (now >= nextReport) {
      ++second;
      char colorGap[16];
      char depthGap[16];
      char imuGap[16];
      if (colorTotal > 0) {
        std::snprintf(colorGap, sizeof(colorGap), "%.0f", colorWorst * 1000.0);
      } else {
        std::snprintf(colorGap, sizeof(colorGap), "-");
      }
      if (depthTotal > 0) {
        std::snprintf(depthGap, sizeof(depthGap), "%.0f", depthWorst * 1000.0);
      } else {
        std::snprintf(depthGap, sizeof(depthGap), "-");
      }
      if (imuTotal > 0) {
        std::snprintf(imuGap, sizeof(imuGap), "%.0f", imuWorst * 1000.0);
      } else {
        std::snprintf(imuGap, sizeof(imuGap), "-");
      }
      worstBoth = std::max(worstBoth, std::max(colorWorst, depthWorst));
      std::printf("%5d %7lld %8s %7lld %8s %8lld %8s %8lld %8lld %8.0f\n", second, colorTotal,
                  colorGap, depthTotal, depthGap, imuTotal, imuGap, colorGrand, depthGrand,
                  worstBoth * 1000.0);
      std::fflush(stdout);
      colorTotal = 0;
      depthTotal = 0;
      colorWorst = 0.0;
      depthWorst = 0.0;
      imuWorst = 0.0;
      nextReport += 1.0;
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }

  color.stop();
  depth.stop();
  if (imu) imu->stop();

  const CaptureStats colorStats = color.stats();
  const CaptureStats depthStats = depth.stats();
  std::printf("\n---- stream-probe summary ----\n");
  std::printf("  colour: ok=%lld fail=%lld reopen=%d\n", colorStats.ok, colorStats.fail,
              colorStats.reopenCount);
  if (!colorStats.detail.empty()) std::printf("          detail: %s\n", colorStats.detail.c_str());
  std::printf("  depth : ok=%lld fail=%lld reopen=%d\n", depthStats.ok, depthStats.fail,
              depthStats.reopenCount);
  if (!depthStats.detail.empty()) std::printf("          detail: %s\n", depthStats.detail.c_str());
  if (imu) {
    std::printf("  imu   : frames=%lld packets=%lld crc_err=%lld\n", imu->frames(),
                imu->packetsParsed(), imu->crcErrors());
  }

  std::printf("\n  VERDICT: ");
  const bool colorDead = colorStats.ok == 0;
  const bool depthDead = depthStats.ok == 0;
  if (colorDead && depthDead) {
    std::printf("BOTH video streams produced nothing.\n"
                "    The devices opened but no frame arrived, so this is below the\n"
                "    viewer: USB link, board state, or another process holding them.\n");
  } else if (colorStats.reopenCount > 0 || depthStats.reopenCount > 0) {
    std::printf("a stream was REOPENED mid-run (%d colour, %d depth).\n"
                "    ReadSample failed or hit end-of-stream, which means the board\n"
                "    stopped streaming or the USB link dropped. This is the signature\n"
                "    of a bandwidth/power problem, not a parsing bug.\n",
                colorStats.reopenCount, depthStats.reopenCount);
  } else if (colorDead || depthDead) {
    std::printf("%s produced nothing while the other stream ran.\n"
                "    That isolates the fault to that one pipeline.\n",
                colorDead ? "colour" : "depth");
  } else {
    std::printf("both video streams stayed up for the whole run.\n"
                "    If the viewer still freezes, the cause is on the host side:\n"
                "    per-frame work starving the queues, or the UI thread blocking.\n");
  }
  std::fflush(stdout);
  return 1;
}

// Shortest signed difference between two angles, in degrees.  Without this, a
// yaw crossing +/-180 makes a 0.1 deg step look like a 359.9 deg jump.
double wrapDeltaDeg(double current, double previous) {
  double delta = std::fmod(current - previous, 360.0);
  if (delta > 180.0) delta -= 360.0;
  if (delta < -180.0) delta += 360.0;
  return delta;
}

// --imu-axis-probe: MEASURE which panel angle each physical rotation drives.
//
// WHY THIS EXISTS
// ---------------
// Two attempts were made to fix the attitude direction by reasoning about axis
// names, and both were wrong, because applyMount() rotates the sensor frame: a
// rotation about "board Y" does not appear as pitch.  This probe removes the
// guesswork by correlating the raw gyro (measured) against the rate of change of
// the DISPLAYED roll/pitch/yaw (what the operator sees).
//
// READING THE OUTPUT
// ------------------
// The gyro column names are SENSOR axes.  What matters is the `dominant` result:
// "gyro<A> -> <angle> <sign>" says a rotation about sensor A shows up as <angle>,
// and a negative sign means the displayed number moves the opposite way from the
// rotation.  If the gyro peaks at noise level (~0.1 dps) for a rotation you clearly
// performed, then the arrow you matched it to is not that sensor axis - which is a
// LABEL bug in the wireframe, not an attitude bug.
int runImuAxisProbe(const Config& cfg, int seconds) {
  if (cfg.imuPort.empty()) {
    std::fputs("--imu-axis-probe needs --imu-port COM<n>\n", stderr);
    return 2;
  }
  SourceStatus status{"IMU"};
  ImuSource source(cfg, &status);
  source.prepare(executableDirectory());
  source.start();

  // Let the port open and the timestamp scale calibrate.
  std::printf("imu-axis-probe: waiting for the stream ...\n");
  std::fflush(stdout);
  const double readyDeadline = monotonicSeconds() + 8.0;
  while (monotonicSeconds() < readyDeadline) {
    if (source.frames() > 50) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  if (source.frames() == 0) {
    std::printf("imu-axis-probe: no IMU samples arrived. Check --imu-port and the board.\n");
    source.stop();
    return 0;
  }

  std::printf("\nRotate the board SLOWLY about ONE axis at a time, pausing between.\n"
              "Recording for %d s ...\n\n", seconds);
  // These are ABSOLUTE panel angles, not deltas.  The header used to say
  // "dRoll dPitch dYaw" while printing the absolute values, which made the
  // recorded log read as if a steady 90 deg heading were a 90 deg/s rate.
  std::printf("%7s %9s %9s %9s | %8s %8s %8s\n", "t(s)", "gyroX", "gyroY", "gyroZ",
              "roll", "pitch", "yaw");
  std::fflush(stdout);

  // Accumulators for the correlation.  For every (gyro axis, panel angle) pair we
  // keep the sums needed for a Pearson coefficient, computed on the RATE values.
  double sumG[3] = {0.0}, sumE[3] = {0.0};
  double sumGG[3] = {0.0}, sumEE[3] = {0.0};
  double sumGE[3][3] = {{0.0}};
  long long n = 0;

  std::deque<ImuSnapshot> history;
  const double start = monotonicSeconds();
  double nextReport = start + 1.0;
  ImuSnapshot previous;
  bool havePrevious = false;

  while (true) {
    const double now = monotonicSeconds();
    if (now - start >= seconds) break;

    history.clear();
    source.historyCopy(&history);
    if (history.size() >= 2) {
      const ImuSnapshot& sample = history.back();
      if (!havePrevious || sample.timestampUs != previous.timestampUs) {
        if (havePrevious) {
          const double dt = (sample.timestampUs - previous.timestampUs) * 1e-6;
          if (dt > 1e-4 && dt < 0.2) {
            const double gx = sample.gyroDps[0];
            const double gy = sample.gyroDps[1];
            const double gz = sample.gyroDps[2];
            // Unwrap each angle before differentiating.  Yaw wraps at +/-180 and a
            // single wrap produces a +/-360/dt spike that is thousands of degrees
            // per second, which completely dominates the correlation and can flip
            // its sign.  The naive difference was doing exactly that.
            const double dr =
                wrapDeltaDeg(sample.attitude.roll, previous.attitude.roll) / dt;
            const double dp =
                wrapDeltaDeg(sample.attitude.pitch, previous.attitude.pitch) / dt;
            const double dy =
                wrapDeltaDeg(sample.attitude.yaw, previous.attitude.yaw) / dt;
            const double g[3] = {gx, gy, gz};
            const double e[3] = {dr, dp, dy};
            // Skip frames where nothing is moving: they add no information and
            // would swamp the correlation with zeros.
            const double motion = std::fabs(gx) + std::fabs(gy) + std::fabs(gz) +
                                  std::fabs(dr) + std::fabs(dp) + std::fabs(dy);
            if (motion > 5.0) {
              for (int i = 0; i < 3; ++i) {
                sumG[i] += g[i];
                sumGG[i] += g[i] * g[i];
                sumE[i] += e[i];
                sumEE[i] += e[i] * e[i];
                for (int j = 0; j < 3; ++j) sumGE[i][j] += g[i] * e[j];
              }
              ++n;
            }
          }
        }
        previous = sample;
        havePrevious = true;
      }

      if (now >= nextReport) {
        std::printf("%7.1f %9.1f %9.1f %9.1f | %8.1f %8.1f %8.1f\n", now - start,
                    sample.gyroDps[0], sample.gyroDps[1], sample.gyroDps[2],
                    sample.attitude.roll, sample.attitude.pitch, sample.attitude.yaw);
        std::fflush(stdout);
        nextReport += 1.0;
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }

  source.stop();

  std::printf("\n---- imu-axis-probe summary (%lld motion samples) ----\n", n);
  if (n < 10) {
    std::printf("  Too little motion recorded. Rotate the board clearly and re-run.\n");
    return 1;
  }

  // Pearson correlation between each gyro axis and each displayed angle rate.
  auto correlation = [&](int gi, int ei) {
    const double num = static_cast<double>(n) * sumGE[gi][ei] - sumG[gi] * sumE[ei];
    const double varG = static_cast<double>(n) * sumGG[gi] - sumG[gi] * sumG[gi];
    const double varE = static_cast<double>(n) * sumEE[ei] - sumE[ei] * sumE[ei];
    const double den = std::sqrt(varG * varE);
    return den > 1e-9 ? num / den : 0.0;
  };

  const char* gyroName[3] = {"gyroX", "gyroY", "gyroZ"};
  const char* angleName[3] = {"roll", "pitch", "yaw"};
  std::printf("  %-7s %8s %8s %8s   dominant\n", "", angleName[0], angleName[1],
              angleName[2]);
  int dominantAngle[3] = {0, 0, 0};
  double dominantR[3] = {0.0, 0.0, 0.0};
  for (int gi = 0; gi < 3; ++gi) {
    double r[3];
    int best = 0;
    for (int ei = 0; ei < 3; ++ei) {
      r[ei] = correlation(gi, ei);
      if (std::fabs(r[ei]) > std::fabs(r[best])) best = ei;
    }
    dominantAngle[gi] = best;
    dominantR[gi] = r[best];
    std::printf("  %-7s %+8.3f %+8.3f %+8.3f   %s %s%s\n", gyroName[gi], r[0], r[1], r[2],
                angleName[best], r[best] > 0 ? "+" : "-",
                std::fabs(r[best]) > 0.7 ? "" : " (weak - rotate more decisively)");
  }

  // WHAT "CORRECT" MEANS.
  //
  // The expected pairing follows the CONFIGURED mount, not a fixed table.  A board
  // mounted turned by 90 degrees legitimately exchanges which panel angle each gyro
  // axis drives, and hard-coding the identity table here would report that correct
  // display as broken.
  //
  // Two earlier versions of this logic were actively harmful:
  //   * the first demanded a positive correlation for every pair while mountQuat()
  //     was RotX(-90), which legitimately inverted one axis; it "fixed" a correct
  //     display and drove three rounds of wrong sign flips.
  //   * it also read correlations that ALREADY had --imu-flip-axes applied and then
  //     printed those same flags as the recommendation, so running it with "y" said
  //     "Recommended: y" forever.
  //
  // The recommendation now accounts for the mount and the current flags, and reports
  // when nothing needs changing instead of echoing the current state as advice.
  const double expectedSign[3] = {+1.0, +1.0, +1.0};
  // Derive which panel angle each gyro axis is expected to drive at this mount.
  int expectedAngle[3] = {0, 1, 2};
  {
    for (int gi = 0; gi < 3; ++gi) {
      double e[3] = {0.0, 0.0, 0.0};
      e[gi] = 20.0;
      const Quat mounted =
          applyMount(eulerToQuat(e[0], e[1], e[2]), cfg.imuMountRotDeg);
      const Euler shown = quatToEulerDeg(mounted);
      const double mag[3] = {std::fabs(shown.roll), std::fabs(shown.pitch),
                             std::fabs(shown.yaw)};
      int best = 0;
      for (int i = 1; i < 3; ++i) {
        if (mag[i] > mag[best]) best = i;
      }
      expectedAngle[gi] = best;
    }
  }

  const bool current[3] = {cfg.flipX(), cfg.flipY(), cfg.flipZ()};
  bool want[3] = {current[0], current[1], current[2]};
  std::printf("\n  expected vs measured (mount-rot %.0f deg: gyroX->%s, gyroY->%s,\n"
              "  gyroZ->%s)\n",
              cfg.imuMountRotDeg, angleName[expectedAngle[0]],
              angleName[expectedAngle[1]], angleName[expectedAngle[2]]);
  for (int gi = 0; gi < 3; ++gi) {
    const int ei = dominantAngle[gi];
    const bool trust = std::fabs(dominantR[gi]) > 0.5;
    // Did this gyro axis land on the angle the mount predicts?
    const bool rightAngle = (ei == expectedAngle[gi]);
    if (!trust) {
      std::printf("  %-7s %-5s -> %-5s  (weak, ignored)\n", gyroName[gi],
                  rightAngle ? "ok" : "?", angleName[ei]);
      continue;
    }
    // A flipped angle has its correlation negated, so compare against the
    // expectation adjusted for the flags currently applied.
    const double got = dominantR[gi];
    const double wantSign = expectedSign[gi] * (current[ei] ? -1.0 : 1.0);
    const bool signOk = (got > 0.0) == (wantSign > 0.0);
    std::printf("  %-7s -> %-5s %+6.2f  %s%s\n", gyroName[gi], angleName[ei], got,
                rightAngle ? "" : "(unexpected angle) ",
                signOk ? "sign ok" : "SIGN WRONG");
    if (!signOk) want[ei] = !want[ei];  // toggling the flag reverses this rate
  }

  std::printf("\n  Recommended: --imu-flip-axes ");
  bool any = false;
  for (int i = 0; i < 3; ++i) {
    if (!want[i]) continue;
    std::printf("%s%s", any ? "," : "", i == 0 ? "x" : (i == 1 ? "y" : "z"));
    any = true;
  }
  std::printf("%s", any ? "" : "none");
  const bool unchanged = want[0] == current[0] && want[1] == current[1] &&
                         want[2] == current[2];
  std::printf("%s\n", unchanged ? "   (already in effect - nothing to change)" : "");

  std::printf("\n  Note: flag letters name PANEL axes, not board axes.  --imu-flip-axes x\n"
              "  negates roll, y negates pitch, z negates yaw.  In the Z-up frame the panel\n"
              "  uses (vertical axis = Z), a positive rotation about each sensor axis is\n"
              "  expected to show a positive angle, so a flip normally means the IMU is\n"
              "  mounted rotated rather than that the maths is wrong.\n");
  std::fflush(stdout);
  return 1;
}

// Non-zero when the process should exit right after a diagnostic command.
int runDiagnostics(const Config& cfg) {  if (cfg.listDevices) {
    std::printf("%s\n", formatDeviceListings(listVideoDevices()).c_str());
    std::fflush(stdout);
    return 1;
  }
  if (cfg.listComPorts) {
    const std::vector<ComPortInfo> ports = listComPorts();
    if (ports.empty()) {
      std::printf("com ports: none present (is the board's USB CDC link plugged in?)\n");
    } else {
      std::printf("com ports: %zu present\n", ports.size());
      for (const ComPortInfo& port : ports) {
        std::printf("  %-8s %s\n", port.device.c_str(), port.description.c_str());
      }
    }
    std::fflush(stdout);
    return 1;
  }
  if (cfg.imuProbeSeconds > 0) {
    if (cfg.imuPort.empty()) {
      std::fputs("--imu-probe needs --imu-port COM<n>\n", stderr);
      return 2;
    }
    SourceStatus status{"IMU"};
    ImuSource source(cfg, &status);
    source.prepare(std::string());
    std::printf("%s", source.probeRead(cfg.imuProbeSeconds).c_str());
    std::fflush(stdout);
    return 1;
  }
  if (cfg.ptsProbeSeconds > 0) {
    runPtsProbe(cfg, cfg.ptsProbeSeconds);
    return 1;
  }
  if (cfg.depthProbeSeconds > 0) {
    runDepthProbe(cfg, cfg.depthProbeSeconds);
    return 1;
  }
  if (cfg.streamProbeSeconds > 0) {
    runStreamProbe(cfg, cfg.streamProbeSeconds);
    return 1;
  }
  if (cfg.imuAxisProbeSeconds > 0) {
    runImuAxisProbe(cfg, cfg.imuAxisProbeSeconds);
    return 1;
  }
  if (!cfg.probe) return 0;

  std::printf("probe: reading %d sample(s) per enabled source\n", cfg.probeSamples);
  std::fflush(stdout);

  if (!cfg.noColor) {
    DeviceSpec spec;
    spec.width = kBoardColorW;
    spec.height = kBoardColorH;
    spec.subtypeName = "MJPG";
    spec.fallbackIndex = cfg.colorIndex;
    spec.preferredName = cfg.colorDevice;
    spec.autoDetect = cfg.colorIndexAuto;
    spec.label = "colour";
    MfCapture capture(spec);
    std::string error;
    if (!capture.open(&error)) {
      std::printf("colour: open failed: %s\n", error.c_str());
    } else {
      std::printf("%s", capture.probeRead(cfg.probeSamples, 5.0).c_str());
    }
    std::fflush(stdout);
  }

  if (!cfg.noDepth) {
    DeviceSpec spec;
    spec.width = kBoardDepthW;
    spec.height = kBoardDepthH;
    spec.subtypeName = "YUY2";
    spec.fallbackIndex = cfg.depthIndex;
    spec.autoDetect = cfg.depthIndexAuto;
    spec.label = "depth";
    MfCapture capture(spec);
    std::string error;
    if (!capture.open(&error)) {
      std::printf("depth: open failed: %s\n", error.c_str());
    } else {
      std::printf("%s", capture.probeRead(cfg.probeSamples, 5.0).c_str());
    }
    std::fflush(stdout);
  }

  return 1;
}

// Stored colour frame: the raw JPEG plus the parsed AXTS metadata.  Keeping the
// JPEG (not a decoded Mat) is what lets the renderer always decode only the
// frame it is about to show.
struct ColorFrame {
  ColorMeta meta;
  std::vector<uint8_t> jpeg;
};

std::string executableDirectory() {
#if defined(_WIN32)
  char path[MAX_PATH] = {0};
  const DWORD length = GetModuleFileNameA(nullptr, path, MAX_PATH);
  if (length == 0) return std::string();
  std::string full(path, length);
  const size_t slash = full.find_last_of("\\/");
  return slash == std::string::npos ? std::string() : full.substr(0, slash);
#else
  return std::string();
#endif
}

// Mirrors _resolve_ffmpeg(): with no argument, look next to the executable and
// then on PATH.  Kept only so `--sync pts` can report whether a legacy FFmpeg
// pipeline would be available; the C++ build does not need FFmpeg itself.
bool fileExists(const std::string& path) {
  std::FILE* file = std::fopen(path.c_str(), "rb");
  if (file == nullptr) return false;
  std::fclose(file);
  return true;
}

std::string resolveOnPath(const std::string& name) {
  const char* pathEnv = std::getenv("PATH");
  if (pathEnv == nullptr) return std::string();
  const std::string path = pathEnv;
  size_t start = 0;
  while (start <= path.size()) {
    size_t sep = path.find(';', start);
    if (sep == std::string::npos) sep = path.size();
    const std::string dir = path.substr(start, sep - start);
    if (!dir.empty()) {
      const std::string candidate = dir + "\\" + name;
      if (fileExists(candidate)) return candidate;
    }
    start = sep + 1;
  }
  return std::string();
}

class App {
 public:
  explicit App(const Config& cfg) : cfg_(cfg), layout_(buildLayout(cfg)) {}

  int run();

 private:
  void setupSources();
  void shutdownSources();
  void uiFrame(double now);

  // Rendering blocks, each the C++ twin of one Python section.
  void drawColorPanel(double now);
  void drawDepthPanel(double now);
  void drawImuPanel(double now);
  void updateColorSyncMode(double now);
  void updateDepthSyncMode(double now);    // --sync pts path
  void updateDepthLatestMode(double now);  // --sync off path
  void updateStatuses(double now);
  // Drops every stale frame and re-arms the pairing state after a source
  // outage.  See the comment on the definition for why this is mandatory.
  void resyncAfterOutage(const char* reason);
  // Keeps colorStore_/depthStore_ in step with the pairing queues.
  //
  // HISTORY: the stores used to be trimmed ONLY inside rememberColorFrame() /
  // rememberDepthFrame(), i.e. when the queue exceeded 8 entries at PUSH time.
  // SyncTracker::take() pops the queue directly, though, so on every frame that
  // actually pairs the queue shrinks while the store keeps the payload.  The two
  // sides therefore drift apart without bound: measured 45 s of runtime left
  // cs=1333 and ds=1314 entries alive - about 1.1 GB of mosaic JPEGs plus raw
  // depth frames.
  //
  // That growth is what killed the stream.  Once private bytes climb into the
  // gigabytes the USB/UVC driver can no longer allocate its own staging buffers,
  // frames stop arriving, the depth source goes STALE and - because nothing frees
  // the memory - it never recovers.  The symptom looked like a depth bug, but the
  // depth pipeline was healthy the whole time (--depth-probe: 899/899 frames
  // decoded at 30.11 fps).
  void trimStores();
  // Reopens a capture whose stream went silent, with a cooldown so a genuinely
  // absent device is not hammered.  See the call site for why the trigger is
  // elapsed time rather than an error count.
  void watchdogCapture(MfCapture* capture, const char* label);
  std::string syncBarText() const;
  std::string depthBarText() const;

  bool decodeColorInto(const ColorFrame& frame);
  bool decodeDepthInto(const uint8_t* data, size_t size);
  void rememberColorFrame(const RawSample& sample);
  void rememberDepthFrame(const RawSample& sample);

  const Config& cfg_;
  Layout layout_;

  SourceStatus colorStatus_ = SourceStatus{"COLOR"};
  SourceStatus depthStatus_ = SourceStatus{"DEPTH"};
  SourceStatus imuStatus_ = SourceStatus{"IMU"};
  std::vector<SourceStatus*> statuses_;

  // Capture side.
  std::unique_ptr<MfCapture> colorCapture_;
  std::unique_ptr<MfCapture> depthCapture_;
  std::unique_ptr<ImuSource> imu_;

  // Frame store.  8 entries is what the Python build used: two to three frames
  // of pipeline lag must fit, or the same-capture partner is already gone.
  //
  // The pairing queues carry `seq`; the payloads live in these maps so a queue
  // pop cannot invalidate an index the way a deque position would.
  std::map<long long, ColorFrame> colorStore_;
  std::map<long long, std::vector<uint8_t>> depthStore_;
  std::deque<DepthItem> depthQueue_;
  std::deque<ColorItem> colorQueue_;
  SyncTracker tracker_;
  std::vector<RawSample> drainBuffer_;

  // Decoded panels.
  Canvas canvas_;
  cv::Mat colorPanel_;
  cv::Mat depthVis_;
  bool hasDepthVis_ = false;

  // Latest state shown on screen.
  long long lastColorSeq_ = 0;
  long long lastDepthSeq_ = 0;
  double lastColorPtsUs_ = -1.0;
  double lastDepthPtsUs_ = -1.0;
  // The stereo eye-pair time from the SAME JPEG as the mosaic on screen.  Kept
  // next to lastColorPtsUs_ because both come out of one AXTS segment, so their
  // difference describes the board's own stamping, not any host-side matching.
  double lastStereoPtsUs_ = 0.0;
  // Per-frame offset between the two sensor modules (6-cam minus stereo),
  // measured from the same AXTS segment.  Used to move the 6-cam stamp into the
  // depth module's time base before comparing it with a depth stamp.
  double lastVinOffset_ = 0.0;
  bool hasStereoPts_ = false;
  bool hasColorPts_ = false;
  bool hasDepthPts_ = false;
  double lastPairTime_ = 0.0;
  DepthMeta lastDepthMeta_;
  bool hasDepthMeta_ = false;

  // Previous observed state of each video source, used to detect a STALE -> OK
  // recovery.  A state EDGE is the only reliable signal that the stream came
  // back: the capture layer keeps its own frame counter, so "frames are arriving
  // again" alone cannot be distinguished from "frames never stopped".
  State lastColorState_ = State::Connecting;
  State lastDepthState_ = State::Connecting;
  // Set while the depth stream is unusable.  While true, the sync path stops
  // trying to pair and simply shows the newest mosaic, so a dead depth stream
  // cannot freeze the picture (which is what the operator reported as
  // "does not recover after the stream drops out").
  bool depthOutage_ = false;

  // Last time the watchdog forced a reopen per source, keyed by label.
  std::map<std::string, double> lastWatchdogFire_;
  // Next time each source may print its watchdog diagnostic (per-label throttle).
  std::map<std::string, double> watchdogDiagNext_;

  ImuSnapshot syncedImu_;
  bool hasSyncedImu_ = false;
  double syncDeltaUs_ = 0.0;

  // The anchor all three panels are described against in --sync pts.
  //
  // The requirement for that mode is that depth, mosaic and IMU are aligned, so
  // every readout has to be traceable to ONE instant.  Printing each source's
  // own raw stamp made the windows disagree by the modules' clock offset even
  // when the pairing was exact, which read as a sync failure.
  //
  // Two clock bases exist and BOTH are legitimate: stereo (where depth and IMU
  // live) and 6-cam (where the mosaic lives).  They are the same instant in two
  // bases, so an anchor may be expressed in either one.
  //
  // CRITICAL separation, kept as two functions on purpose:
  //
  //   pairingRefUs()  the anchor shared by everything in --sync pts.
  //
  // On the current firmware this is the RAW 6-cam stamp, and the depth stream
  // is stamped on the same base (measured: 6-cam minus depth ~= -1015 us), so
  // the two are directly comparable without any offset arithmetic.
  double pairingRefUs() const { return lastColorPtsUs_; }  // raw 6-cam stamp

  // Converts a 6-cam base anchor into the IMU's own base.
  //
  // The IMU is an independent serial stream.  On the OLD firmware its stamps
  // landed in the stereo base (measured: imu - eye ~= 0, imu - 6-cam ~= -99 ms),
  // so the module gap had to be SUBTRACTED here.  On the current firmware the
  // gap is 0 and the subtraction is a no-op, but the call is kept because
  // ImuSource::match() must always compare against an anchor expressed in the
  // samples' own base - if a future board reintroduces the offset, this is the
  // one place that has to change.
  double anchorInImuBase() const { return pairingRefUs() - lastVinOffset_; }

  TransitionLogger transitions_;
  FpsState colorFps_;
  FpsState depthFps_;
  FpsState imuFps_;
  // Every PTS seen this round, not just the newest.  A UI round can drain two or
  // more frames when the renderer falls behind, and feeding only the last one
  // collapses two intervals into one - which the median then reports as a
  // sudden halving of the frame rate.
  std::vector<double> colorPtsThisRound_;
  // Counts colour frames accepted this run; used by --keep-mosaic to pick which
  // native JPEG to spool to disk.
  long long colorFrameCount_ = 0;
  // seq of the colour frame actually decoded onto the canvas.  --keep-mosaic
  // reads it because lastColorSeq_ is only maintained by the non-sync path.
  long long lastShownColorSeq_ = -1;
  // Depth frames still to be discarded at the start of --sync pts.  Defaults to
  // 0 on this firmware because the module offset it compensated for is gone;
  // initialised from --depth-drop.
  int depthDropRemaining_ = 0;
  std::vector<double> depthPtsThisRound_;
  double lastCalWarn_ = 0.0;
  long long loop_ = 0;
  // Why depth frames were discarded, counted separately.  A frozen depth panel
  // with a healthy capture layer can only mean the acceptance filter is dropping
  // everything, and these counters name which filter it is:
  //   seen      frames handed to rememberDepthFrame()
  //   noHeader  no RVLD header at all
  //   noStamp   RVLD v1 (no capture time) -> unpaired-able
  //   dropped   consumed by the start-up drop-frames shift
  long long depthIntakeSeen_ = 0;
  long long depthRejectedNoHeader_ = 0;
  long long depthRejectedNoStamp_ = 0;
  long long depthDroppedByDrop_ = 0;

  // Per-phase timings for the current UI round, in milliseconds.  Printed by
  // --debug because "the picture froze" cannot be diagnosed from stamps: the
  // frozen panel keeps showing its last value, so the stamps look plausible
  // while the loop is actually spending its whole budget somewhere.
  //
  //   lastRoundMs_  whole uiFrame()      - near the 16.7 ms budget means the
  //                                        renderer, not the source, is the limit
  //   lastDecodeMs_ JPEG + RVL decode    - the heaviest fixed cost per frame
  //   lastDrawMs_   canvas drawing       - OpenCV putText/resize work
  //   lastShowMs_   imshow + waitKey(1)  - includes the GUI message pump
  double lastRoundMs_ = 0.0;
  double lastDecodeMs_ = 0.0;
  double lastDrawMs_ = 0.0;
  double lastShowMs_ = 0.0;
  double lastRoundStart_ = 0.0;
  double decodeAccumMs_ = 0.0;
  double drawStarted_ = 0.0;
  bool running_ = true;
};

// ---------------------------------------------------------------------------
// Source setup - the C++ twin of the source section in main().
// ---------------------------------------------------------------------------
void App::setupSources() {
  statuses_ = {&colorStatus_, &depthStatus_, &imuStatus_};

  colorStatus_.state = cfg_.noColor ? State::Disabled : State::Connecting;
  depthStatus_.state = cfg_.noDepth ? State::Disabled : State::Connecting;
  imuStatus_.state = cfg_.imuEnabled() ? State::Connecting : State::Disabled;
  if (cfg_.noColor) colorStatus_.detail = "disabled by --no-color";
  if (cfg_.noDepth) depthStatus_.detail = "disabled by --no-depth";
  if (cfg_.noImu) {
    imuStatus_.detail = "disabled by --no-imu";
  } else if (cfg_.imuPort.empty()) {
    imuStatus_.detail = "no COM port configured";
  }

  // Colour: the board mosaic, always drained with history so --sync pts can
  // pair it with depth.
  if (!cfg_.noColor) {
    DeviceSpec spec;
    spec.width = kBoardColorW;
    spec.height = kBoardColorH;
    spec.subtypeName = "MJPG";
    spec.fallbackIndex = cfg_.colorIndex;
    spec.preferredName = cfg_.colorDevice;
    spec.autoDetect = cfg_.colorIndexAuto;
    spec.label = "colour";
    colorCapture_.reset(new MfCapture(spec, 8));
    std::string error;
    if (!colorCapture_->open(&error)) {
      colorStatus_.state = State::Offline;
      colorStatus_.detail = error;
    } else {
      colorCapture_->start();
    }
  }

  // Depth: raw YUY2, history only when pairing.
  if (!cfg_.noDepth) {
    DeviceSpec spec;
    spec.width = kBoardDepthW;
    spec.height = kBoardDepthH;
    spec.subtypeName = "YUY2";
    spec.fallbackIndex = cfg_.depthIndex;
    spec.autoDetect = cfg_.depthIndexAuto;
    spec.label = "depth";
    depthCapture_.reset(new MfCapture(spec, cfg_.sync == "pts" ? 8 : 0));
    // Arm the start-up frame drop.  The depth stamps trailed the mosaic's 6-cam
    // stamps by ~99 ms on older firmware.  The current board stamps one time
    // base, so this no longer changes the pairing result; the default of 3 is
    // kept because it is the field-verified configuration.
    if (cfg_.sync == "pts") {
      depthDropRemaining_ = cfg_.depthSyncDropFrames;
      if (depthDropRemaining_ > 0) {
        std::printf("sync: discarding the first %d depth frame(s) to align with the 6-cam clock\n",
                    depthDropRemaining_);
        std::fflush(stdout);
      }
    }
    std::string error;
    if (!depthCapture_->open(&error)) {
      depthStatus_.state = State::Offline;
      depthStatus_.detail = error;
    } else {
      depthCapture_->start();
    }
  }

  if (cfg_.imuEnabled()) {
    imu_.reset(new ImuSource(cfg_, &imuStatus_));
    imu_->prepare(executableDirectory());
    imu_->start();
  }
}

void App::shutdownSources() {
  if (imu_ != nullptr) imu_->stop();
  if (colorCapture_ != nullptr) colorCapture_->stop();
  if (depthCapture_ != nullptr) depthCapture_->stop();
}

// ---------------------------------------------------------------------------
// Frame bookkeeping
// ---------------------------------------------------------------------------
void App::rememberColorFrame(const RawSample& sample) {
  const std::optional<ColorMeta> meta = parseColorMeta(sample.bytes.data(), sample.bytes.size());
  if (!meta.has_value()) return;  // no AXTS -> cannot be paired or labelled

  ColorFrame frame;
  frame.meta = meta.value();
  frame.jpeg = sample.bytes;
  colorStore_[sample.seq] = std::move(frame);

  ColorItem item;
  item.ptsUs = static_cast<double>(meta->timestampUs);
  item.seq = sample.seq;
  item.payload = 0;  // the seq is the key; payload is unused here
  item.stereoPtsUs = static_cast<double>(meta->stereoPtsUs);
  colorQueue_.push_back(item);
  while (colorQueue_.size() > 8) {
    // Keep the store in step with the pairing queue so memory stays bounded.
    colorStore_.erase(colorQueue_.front().seq);
    colorQueue_.pop_front();
  }
  colorPtsThisRound_.push_back(item.ptsUs);
  ++colorFrameCount_;
}

void App::rememberDepthFrame(const RawSample& sample) {
  ++depthIntakeSeen_;
  size_t payloadOffset = 0;
  const std::optional<DepthMeta> meta =
      parseDepthHeader(sample.bytes.data(), sample.bytes.size(), &payloadOffset);
  if (!meta.has_value()) {
    ++depthRejectedNoHeader_;
    depthStatus_.state = State::Error;
    if (depthStatus_.detail.empty()) depthStatus_.detail = "RVLD payload not found";
    return;
  }
  if (!meta->hasTimestamp) {
    // Version-1 frames carry no capture time, so they cannot be paired.  Counting
    // them separately matters: if the board ever downgrades to v1 mid-run the
    // depth panel silently stops updating while every other signal looks fine.
    ++depthRejectedNoStamp_;
    return;
  }
  if (depthDropRemaining_ > 0) {
    --depthDropRemaining_;
    ++depthDroppedByDrop_;
    return;
  }

  // Optional start-up shift: discard the first few depth frames so the depth
  // stamps line up with the mosaic's 6-cam stamps.  This was needed on firmware
  // where the two modules were stamped on different bases; the current board
  // stamps one base, so it no longer changes the result, but the default is kept
  // at 3 because that is the field-verified configuration.
  //
  // Only the FIRST N frames are discarded, not every Nth.  The two streams then
  // advance one-for-one, which is what keeps them aligned for the whole run: a
  // one-time shift, not a decimation.
  depthStore_[sample.seq] = sample.bytes;
  DepthItem item;
  item.ptsUs = static_cast<double>(meta->timestampUs);
  item.seq = sample.seq;
  item.payload = 0;
  depthQueue_.push_back(item);
  while (depthQueue_.size() > 8) {
    depthStore_.erase(depthQueue_.front().seq);
    depthQueue_.pop_front();
  }
  depthPtsThisRound_.push_back(item.ptsUs);
}

// Throws away every queued frame and re-arms the pairing state.
//
// Why this is not optional
// ------------------------
// SyncTracker::take() CONSUMES the entries it inspects: a successful pair pops
// everything up to and including the match, and the "nothing matched" branch pops
// one of the two heads.  When a source goes quiet for longer than the stale
// threshold the tracker therefore ends up with a half-drained colour queue and
// an empty depth queue, while the depth store still holds the payloads those
// queue entries referred to.
//
// When the stream comes back, the new depth frames carry stamps that are now
// several hundred milliseconds past the residues still sitting in the colour
// queue.  The raw gap exceeds kPairExactToleranceUs, so `take()` refuses to pair,
// pops a head, refuses again, pops again - and because it keeps choosing the
// OLDER head, it walks the colour queue faster than the depth frames arrive.  The
// queues never regain a common stamp, so no pair is ever produced again and the
// picture stays frozen on the last decoded frame.  Nothing in the old code
// cleared that state, which is why the outage was permanent.
//
// Clearing both queues plus the learned offset makes the recovery identical to a
// fresh start: the tracker re-learns the baseline from the frames that are
// arriving now.
void App::resyncAfterOutage(const char* reason) {
  tracker_.reset();
  colorQueue_.clear();
  depthQueue_.clear();
  colorStore_.clear();
  depthStore_.clear();
  lastPairTime_ = 0.0;
  // Re-arm the start-up drop so the depth stamps are shifted onto the 6-cam grid
  // again.  The shift is relative to the streams' own start, and after an outage
  // both streams are starting over.
  depthDropRemaining_ = cfg_.sync == "pts" ? cfg_.depthSyncDropFrames : 0;
  // Keep hasDepthVis_/depthVis_ so the last good map stays on screen rather than
  // flashing a placeholder; the panel is dimmed by the STALE label anyway.
  std::printf("sync: %s - dropped the queued frames and re-arming the pairing state\n", reason);
  std::fflush(stdout);
}

// Frees every payload whose queue entry is gone.
//
// The pairing queue and the payload store are separate containers keyed by the
// same `seq`, and SyncTracker::take() pops the QUEUE only.  Trimming the store
// from the push path is therefore not enough - it only runs when the queue grows
// past its cap, which never happens while pairing keeps draining it.  This is the
// counterpart that has to run right after every pairing attempt.
//
// Only entries NOT referenced by either queue are erased, so a frame that is still
// waiting to be paired keeps its payload.  This runs once per UI frame over at
// most a handful of entries, so the cost is negligible.
void App::watchdogCapture(MfCapture* capture, const char* label) {
  if (capture == nullptr) return;
  const double silent = capture->secondsSinceLastFrame();

  // Surface the measurement itself.  Without this a watchdog that never fires is
  // indistinguishable from one that is not running, and the silent interval is the
  // only number that says whether the capture layer is alive.
  //
  // The throttle is per label: a single shared timer let the healthy colour source
  // consume every slot, so the depth line - the one that matters - never printed.
  if (cfg_.debug) {
    const double nowPrint = monotonicSeconds();
    auto it = watchdogDiagNext_.find(label);
    if (it == watchdogDiagNext_.end() || nowPrint >= it->second) {
      watchdogDiagNext_[label] = nowPrint + 1.0;
      std::printf("watchdog: %s silent=%.1fs lastUpdate=%.1f\n", label, silent,
                  capture->stats().lastUpdate);
      std::fflush(stdout);
    }
  }

  // -1 means no frame has EVER arrived.  Give start-up a generous grace period:
  // the device is still negotiating its media type, and reopening then just
  // restarts the negotiation forever.
  if (silent < 0.0) {
    if (lastWatchdogFire_.find(label) == lastWatchdogFire_.end()) {
      lastWatchdogFire_[label] = monotonicSeconds();
    }
    return;
  }
  if (silent < kWatchdogSilentS) return;

  // Cooldown: a device that is genuinely gone will be silent every round, and
  // re-opening it every 100 ms would flood the console and fight the driver.
  const double now = monotonicSeconds();
  auto it = lastWatchdogFire_.find(label);
  if (it != lastWatchdogFire_.end() && now - it->second < kWatchdogCooldownS) return;
  lastWatchdogFire_[label] = now;

  std::printf("watchdog: %s silent for %.1f s with no read error - forcing a reopen\n",
              label, silent);
  std::fflush(stdout);
  capture->forceReopen();
}

void App::trimStores() {  if (!colorQueue_.empty()) {
    // The queue is ordered by arrival, so everything strictly older than the head
    // can never be paired again.
    const long long oldest = colorQueue_.front().seq;
    for (auto it = colorStore_.begin(); it != colorStore_.end();) {
      it = it->first < oldest ? colorStore_.erase(it) : std::next(it);
    }
  } else {
    colorStore_.clear();
  }

  if (!depthQueue_.empty()) {
    const long long oldest = depthQueue_.front().seq;
    for (auto it = depthStore_.begin(); it != depthStore_.end();) {
      it = it->first < oldest ? depthStore_.erase(it) : std::next(it);
    }
  } else {
    depthStore_.clear();
  }
}

bool App::decodeColorInto(const ColorFrame& frame) {
  const double t0 = monotonicSeconds();
  cv::Mat decoded = decodeQuarter(frame.jpeg.data(), frame.jpeg.size());
  if (decoded.empty()) return false;
  fitInto(decoded, cv::Size(layout_.colorRoi.w, layout_.colorRoi.h), cv::INTER_AREA,
          &colorPanel_);
  decodeAccumMs_ += (monotonicSeconds() - t0) * 1000.0;
  return true;
}

bool App::decodeDepthInto(const uint8_t* data, size_t size) {
  const double t0 = monotonicSeconds();
  std::vector<uint16_t> depth;
  const std::optional<DepthMeta> meta = parseDepthFrame(data, size, &depth);
  if (!meta.has_value()) {
    depthStatus_.state = State::Error;
    if (depthStatus_.detail.empty()) depthStatus_.detail = "RVL decode failed";
    return false;
  }
  lastDepthMeta_ = meta.value();
  hasDepthMeta_ = true;
  depthVis_ = colorizeDepth(depth, meta->width, meta->height, cfg_.depthMax);
  hasDepthVis_ = !depthVis_.empty();
  depthStatus_.state = State::Ok;
  depthStatus_.detail.clear();
  decodeAccumMs_ += (monotonicSeconds() - t0) * 1000.0;
  return hasDepthVis_;
}

// ---------------------------------------------------------------------------
// --sync pts: pair one mosaic with one depth map per rendered frame.
//
// Draining the queue in a loop advanced the picture by two frames at once
// whenever a render overran one input frame - that was the stutter.  One pair
// per frame is the rule.
// ---------------------------------------------------------------------------
void App::updateColorSyncMode(double now) {
  if (cfg_.sync == "pts" && depthCapture_ != nullptr) {
    // With depth present the pair decides which mosaic is shown, so only the
    // capture health is refreshed here.
    refreshVideoStatus(&colorStatus_, colorCapture_->stats().ok,
                       colorCapture_->stats().lastUpdate, now, cfg_.staleColor);
    // Do NOT downgrade to CONNECTING just because colorStore_ is momentarily
    // empty.  trimStores() clears the store whenever the pairing queue drains,
    // which happens on every successful pair - so this test used to flip the
    // state between OK and CONNECTING at frame rate while the stream was
    // perfectly healthy (visible as "color: OK / color: CONNECTING" repeating
    // dozens of times per second in the console).
    //
    // The capture layer's own counter is the honest signal: stats().ok only
    // stops growing when frames really stop arriving, and refreshVideoStatus()
    // already turns that into STALE.
    return;
  }

  // Colour only (--no-depth): keep the latest-frame behaviour so colour + IMU
  // still works.
  if (!colorQueue_.empty()) {
    const ColorItem& newest = colorQueue_.back();
    auto it = colorStore_.find(newest.seq);
    if (it != colorStore_.end() && decodeColorInto(it->second)) {
      lastColorPtsUs_ = newest.ptsUs;
      lastShownColorSeq_ = newest.seq;
      lastStereoPtsUs_ = newest.stereoPtsUs;
      lastVinOffset_ = newest.vinOffsetUs();
      hasStereoPts_ = newest.stereoPtsUs > 0.0;
      hasColorPts_ = true;
      if (imu_ != nullptr) {
        hasSyncedImu_ = imu_->match(anchorInImuBase(), cfg_.matchMaxUs, &syncedImu_, &syncDeltaUs_);
        colorStatus_.detail = hasSyncedImu_ ? "" : "waiting for matched IMU sample";
      }
    }
  }
  refreshVideoStatus(&colorStatus_, colorCapture_->stats().ok, colorCapture_->stats().lastUpdate,
                     now, cfg_.staleColor);
}

void App::updateDepthSyncMode(double now) {
  // A stream that has no depth map yet cannot produce a pair.  Note this is
  // deliberately NOT gated on `state == Ok`:
  //
  //   hasDepthVis_ only becomes true by decoding a pair, and a pair only happens
  //   when this function runs the pairing path.  Gating the pairing path on a
  //   state that the pairing path itself is responsible for reaching is a
  //   deadlock: the state sits at CONNECTING forever and no depth frame is ever
  //   decoded.  That is exactly what happened - the board was streaming 30 fps
  //   perfectly (proved with --depth-probe) while the viewer showed STALE.
  //
  // The correct gate is "has a depth frame ever decoded", which is monotonic: once
  // true it stays true, so the pairing path always runs, and decode failures only
  // affect the display.

  // Refresh the capture-level health FIRST, so the decision below uses this
  // round's numbers rather than the previous round's.
  refreshVideoStatus(&depthStatus_, depthCapture_->stats().ok,
                     depthCapture_->stats().lastUpdate, now, cfg_.staleDepth);

  if (!hasDepthVis_) {
    // Nothing has decoded yet: pair anyway (that is the only way to get the first
    // map) but fall back to the newest mosaic so the colour panel is never blank.
    // Note depthOutage_ is NOT set here - it means "the stream broke after working",
    // which is what the resync path keys on.  Start-up is not an outage.
    if (!colorQueue_.empty()) {
      const ColorItem& newestColor = colorQueue_.back();
      auto it = colorStore_.find(newestColor.seq);
      if (it != colorStore_.end() && decodeColorInto(it->second)) {
        lastColorPtsUs_ = newestColor.ptsUs;
        lastShownColorSeq_ = newestColor.seq;
        lastStereoPtsUs_ = newestColor.stereoPtsUs;
        lastVinOffset_ = newestColor.vinOffsetUs();
        hasStereoPts_ = newestColor.stereoPtsUs > 0.0;
        hasColorPts_ = true;
      }
    }
  }

  const std::optional<PairResult> newest =
      tracker_.take(&colorQueue_, &depthQueue_, 8, cfg_.depthSyncThresholdUs);
  std::optional<PairResult> chosen = newest;

  // If the backlog has grown to the queue limit the renderer is persistently
  // slower than the input; drain the excess so latency cannot grow without
  // bound.  A one-off catch-up is far less objectionable than an ever-growing
  // delay.
  if (colorQueue_.size() >= 8) {
    while (true) {
      const std::optional<PairResult> older =
          tracker_.take(&colorQueue_, &depthQueue_, 8, cfg_.depthSyncThresholdUs);
      if (!older.has_value()) break;
      chosen = older;
    }
  }

  if (chosen.has_value()) {
    const PairResult& pair = chosen.value();
    // Colour: decode the paired mosaic, not the newest one.
    auto colorIt = colorStore_.find(pair.color.seq);
    if (colorIt != colorStore_.end() && decodeColorInto(colorIt->second)) {
      lastColorPtsUs_ = pair.color.ptsUs;
      lastShownColorSeq_ = pair.color.seq;
      // The eye-pair time comes from the same AXTS segment as the mosaic time,
      // so this pair never needs matching - it is inherently one capture.  What
      // the residual exposes is whether the BOARD stamped them consistently.
      lastStereoPtsUs_ = pair.color.stereoPtsUs;
      lastVinOffset_ = pair.color.vinOffsetUs();
      hasStereoPts_ = pair.color.stereoPtsUs > 0.0;
      hasColorPts_ = true;
    }

    // Depth: decode the paired sample, so the panel and its PTS describe the
    // same capture the status bar reports.
    auto depthIt = depthStore_.find(pair.depth.seq);
    if (depthIt != depthStore_.end() &&
        decodeDepthInto(depthIt->second.data(), depthIt->second.size())) {
      lastDepthPtsUs_ = pair.depth.ptsUs;
      hasDepthPts_ = true;
    }

    lastPairTime_ = now;

    if (imu_ != nullptr) {
      hasSyncedImu_ = imu_->match(anchorInImuBase(), cfg_.matchMaxUs, &syncedImu_, &syncDeltaUs_);
      colorStatus_.detail = hasSyncedImu_ ? "" : "waiting for matched IMU sample";
    }
  } else if (!colorQueue_.empty()) {
    // No pair this round: depth is healthy but one refresh behind, so the
    // remaining mosaics are newer than any depth frame and cannot pair yet.
    // Hold the current frame; advancing every round caused the 1,2,1,2 stutter.
    //
    // The old code ALSO advanced when `lastPairTime_` was older than kPairHoldS,
    // which is what made an isolated hiccup permanent: a hold that lasted long
    // enough to advance also destroyed the queue position, and the tracker was
    // never told.  Holding is now unconditional here; the recovery path
    // (resyncAfterOutage) is what handles a real outage.
    (void)now;
  }

  // The status line must describe what is on screen, not what the capture layer
  // wishes it were: with no decoded depth map there is nothing to report, whatever
  // frames are arriving underneath.  This is a label only - it does NOT feed back
  // into whether pairing runs (see the top of this function).
  if (!hasDepthVis_ && depthStatus_.state == State::Ok) {
    depthStatus_.state = State::Connecting;
  }
  // Mark the outage once the stream has stalled, so the recovery path knows to
  // rebuild the pairing state when it returns.  Guarded by hasDepthVis_ so
  // start-up is never mistaken for an outage.
  if (hasDepthVis_ && depthStatus_.state != State::Ok) {
    depthOutage_ = true;
  }
}

void App::updateDepthLatestMode(double now) {
  RawSample newest;
  if (depthCapture_->latestAfter(lastDepthSeq_, &newest)) {
    lastDepthSeq_ = newest.seq;
    if (decodeDepthInto(newest.bytes.data(), newest.bytes.size())) {
      if (lastDepthMeta_.hasTimestamp) {
        // The panel must print the PTS of the frame that is actually on screen.
        lastDepthPtsUs_ = static_cast<double>(lastDepthMeta_.timestampUs);
        hasDepthPts_ = true;
        depthPtsThisRound_.push_back(lastDepthPtsUs_);
      }
    }
  }
  refreshVideoStatus(&depthStatus_, depthCapture_->stats().ok, depthCapture_->stats().lastUpdate,
                     now, cfg_.staleDepth);
  if (depthStatus_.state == State::Ok && !hasDepthVis_) {
    depthStatus_.state = State::Connecting;
  }
}

// ---------------------------------------------------------------------------
// Panels
// ---------------------------------------------------------------------------
void App::drawColorPanel(double now) {
  // The board already burns each tile's own VIN PTS into its bottom-left corner,
  // so normally nothing is drawn here.
  //
  // --sync pts is the exception: in that mode all three panels must show the SAME
  // timestamp (the whole point of the mode is that the three sources are
  // aligned), and the tiles' own numbers are in two different clock bases - t0/t1
  // in the stereo base, t2..t7 in the 6-cam base - so they cannot serve as that
  // shared reference.  One extra line in the mosaic's top-left corner carries it.
  if (colorPanel_.empty()) {
    drawPlaceholder(canvas_.image(), layout_.colorRoi, colorStatus_);
    return;
  }

  cv::Mat panel = canvas_.roi(layout_.colorRoi);
  if (panel.empty()) return;
  if (colorPanel_.cols == panel.cols && colorPanel_.rows == panel.rows) {
    colorPanel_.copyTo(panel);
  } else {
    // Defensive: the decode target is derived from the ROI, so this should not
    // happen, but a resize is always better than a blank panel.
    cv::resize(colorPanel_, panel, panel.size(), 0.0, 0.0, cv::INTER_AREA);
  }
  if (cfg_.sync == "pts" && hasColorPts_) {
    char text[96];
    // One number: the 6-cam stamp.  The depth panel and this line both describe
    // the same capture, so no second number is needed.
    //
    // Microseconds, because that is what the board stamps and what every other
    // panel now shows.  Nothing is scaled here - the value is printed verbatim.
    std::snprintf(text, sizeof(text), "sync pts=%lldus",
                  static_cast<long long>(pairingRefUs()));
    // Dark plate first: the mosaic content varies wildly, and white-on-bright
    // tiles is unreadable.
    const cv::Size size = cv::getTextSize(text, cv::FONT_HERSHEY_SIMPLEX, 0.5, 1, nullptr);
    cv::rectangle(panel, cv::Point(8, 8), cv::Point(14 + size.width, 30),
                  cv::Scalar(0, 0, 0), cv::FILLED);
    cv::putText(panel, text, cv::Point(11, 26), cv::FONT_HERSHEY_SIMPLEX, 0.5,
                cv::Scalar(120, 255, 255), 1, cv::LINE_AA);
  }
  if (colorStatus_.state == State::Stale) {
    dimPanel(panel);
    drawStaleLabel(panel, now - colorStatus_.lastUpdate);
  }
}

void App::drawDepthPanel(double now) {
  if (layout_.gridMode && !cfg_.depthEnabled()) return;
  if (hasDepthVis_) {
    cv::Mat panel = canvas_.roi(layout_.depthRoi);
    if (panel.empty()) return;
    // INTER_NEAREST matches the Python build; the panel is a different size than
    // the 640x384 source whenever the ROI comes from the grid layout.
    if (depthVis_.cols != panel.cols || depthVis_.rows != panel.rows) {
      cv::resize(depthVis_, panel, panel.size(), 0.0, 0.0, cv::INTER_NEAREST);
    } else {
      depthVis_.copyTo(panel);
    }
    if (depthStatus_.state == State::Stale || depthStatus_.state == State::Error) {
      dimPanel(panel);
      std::string label = stateName(depthStatus_.state);
      if (depthStatus_.state == State::Stale) {
        char suffix[32];
        std::snprintf(suffix, sizeof(suffix), " %.1fs", now - depthStatus_.lastUpdate);
        label += suffix;
      }
      const Bgr c = stateColor(depthStatus_.state);
      cv::putText(panel, label, cv::Point(12, 26), cv::FONT_HERSHEY_SIMPLEX, 0.6,
                  cv::Scalar(c.b, c.g, c.r), 2, cv::LINE_AA);
    }
    if (hasDepthMeta_) {
      char text[128];
      double ptsUs = 0.0;
      bool have = false;
      if (cfg_.sync == "pts" && hasDepthPts_) {
        ptsUs = lastDepthPtsUs_;
        have = true;
      } else if (lastDepthMeta_.hasTimestamp) {
        ptsUs = static_cast<double>(lastDepthMeta_.timestampUs);
        have = true;
      }
      if (have) {
        // This panel always prints the stamp of the depth map it is showing.
        //
        // The stamp is used verbatim: the depth stamp is written by the stereo
        // module, and rewriting it into the 6-camera base made the panel read
        // 99 ms ahead of the stereo tiles that carry the very same capture.
        // That gap was pure display arithmetic and looked like a sync failure.
        //
        // Microseconds, unmodified.  The board stamps microseconds and the other
        // panels print microseconds, so dividing by 1000 here would be the only
        // place in the program that re-encodes the number.
        //
        // long long, not int: the board's uptime counter passed 2^31 us (about
        // 36 minutes) almost immediately, and the ms form was chosen years-of-
        // uptime ago when 24 days of ms fit in 32 bits.
        std::snprintf(text, sizeof(text), "pts=%lldus",
                      static_cast<long long>(ptsUs));
        const Bgr t = kColorText;
        // Double size (0.9 vs 0.45), with a dark OUTLINE instead of a filled
        // plate.
        //
        // A solid black rectangle guaranteed contrast but covered a chunk of the
        // depth map, and against the colourized gradient it read as a hole rather
        // than as text.  Drawing the glyphs once thickened in black and then once
        // in the text colour gives the same legibility over any background while
        // leaving the picture underneath visible between the strokes.
        //
        // The baseline moved up from rows-12 to rows-14 because the taller glyphs
        // would otherwise touch the bottom edge.
        const cv::Point pos(10, panel.rows - 14);
        cv::putText(panel, text, pos, cv::FONT_HERSHEY_SIMPLEX, 0.9,
                    cv::Scalar(0, 0, 0), 3, cv::LINE_AA);
        cv::putText(panel, text, pos, cv::FONT_HERSHEY_SIMPLEX, 0.9,
                    cv::Scalar(t.b, t.g, t.r), 1, cv::LINE_AA);
      }
    }
    return;
  }
  drawPlaceholder(canvas_.image(), layout_.depthRoi, depthStatus_);
}

void App::drawImuPanel(double now) {
  if (layout_.gridMode && !cfg_.imuEnabled()) return;

  // Prefer the sample matched to the colour frame, but fall back to the newest
  // raw sample: a missed match must not blank the panel.
  ImuSnapshot snapshot;
  bool have = false;
  if (cfg_.sync == "pts" && hasSyncedImu_) {
    snapshot = syncedImu_;
    have = true;
  } else if (imu_ != nullptr && imu_->snapshot(&snapshot)) {
    have = true;
  }

  if (have) {
    // The panel prints the MATCHED SAMPLE's own stamp, never the sync anchor.
    //
    // It used to print pairingRefUs() in --sync pts, to make all three panels
    // quote one number.  That was actively misleading: pairingRefUs() is the
    // 6-cam stamp, i.e. the SAME VARIABLE the colour panel prints, so the two
    // panels agreed to the microsecond BY CONSTRUCTION while the status bar
    // reported a non-zero `imu-color`.  Both numbers were right, but a reader
    // compares the two panels, sees 0, then sees "imu-color: +976us" and
    // concludes the sync maths is broken.
    //
    // Printing the sample's own stamp makes the three readouts self-consistent:
    //
    //   colour panel - IMU panel   == imu-color   (with the sign flipped)
    //   depth panel  - colour panel == depth-color (sign flipped)
    //
    // so the small differences an operator sees on screen ARE the residuals,
    // and there is nothing left to interpret.  The residual itself is the
    // nearest-neighbour error of a ~400 Hz stream, i.e. up to +-1250 us, which
    // is exactly what an IMU matched by nearest sample must show.
    drawAttitudePanel(canvas_.image(), layout_.imuRoi, snapshot.quat, snapshot.attitude,
                      snapshot.accG, snapshot.gyroDps, cfg_.ahrs.c_str(), imuStatus_,
                      now - imuStatus_.lastUpdate, snapshot.timestampUs);
    return;
  }
  drawPlaceholder(canvas_.image(), layout_.imuRoi, imuStatus_);
}

// ---------------------------------------------------------------------------
// Status bar deltas: imu-color and depth-color
//
// ONE switch: --show-deltas.  It is independent of --sync, on purpose.
//
// These two numbers are the only on-screen evidence of how the streams relate,
// so whether they appear is a display decision, not a pairing one.  Tying them
// to --sync pts meant that turning pairing off silently removed the evidence,
// which is exactly when a clock offset or a stalled source is easiest to spot.
//
// What the number MEANS does still depend on the mode, and that is the
// operator's job to interpret:
//
//   --sync pts + --show-deltas   true residual: the IMU sample was matched to
//                                the exact mosaic on screen, so a small value
//                                means the streams really are aligned.
//   --show-deltas alone          just the gap between the newest stamp of each
//                                source.  Nothing is matched, so it includes the
//                                natural frame stagger and will NOT sit near zero.
std::string App::syncBarText() const {
  if (!cfg_.showDeltas) return std::string();
  if (!hasColorPts_) return std::string();
  if (imu_ == nullptr) return std::string();
  // Two distinct "not yet matched" states, because conflating them made a
  // start-up race look like a permanent failure:
  //
  //   WAITING    nothing to match against yet - the port is still opening or the
  //              timestamp-scale calibration is running. Resolves on its own.
  //   NO MATCH   samples exist but none falls inside matchMaxUs, so the colour
  //              frame really has no IMU partner.
  if (!hasSyncedImu_) {
    // True "not ready yet" cases: the port is still opening, or the timestamp
    // scale is still being measured.  During the latter the history is already
    // filling up with samples stamped by a PROVISIONAL scale, so a bare
    // historySize() check was not enough - it reported NO MATCH while the
    // matcher was simply comparing two different time bases.
    if (!imu_->scaleReady() || imu_->historySize() == 0) return "imu-color: WAITING";
    return "imu-color: NO MATCH";
  }
  char text[64];
  std::snprintf(text, sizeof(text), "imu-color: %+.0fus", syncDeltaUs_);
  return text;
}

std::string App::depthBarText() const {
  if (!cfg_.showDeltas) return std::string();
  if (!hasColorPts_) return std::string();
  if (cfg_.noDepth) return std::string();

  if (depthStatus_.state == State::Ok && hasDepthPts_) {
    // Residual between the anchor and the depth map on screen.  Under the
    // drop-frames design the depth stream was shifted onto the same grid at
    // start-up, so the two stamps are directly comparable.
    const long long liveGap = static_cast<long long>(pairingRefUs()) -
                              static_cast<long long>(lastDepthPtsUs_);
    char text[64];
    std::snprintf(text, sizeof(text), "depth-color: %+.0fus", static_cast<double>(liveGap));
    return text;
  }
  if (depthStatus_.state == State::Ok) return "depth-color: NO PAIR";
  if (depthStatus_.state == State::Connecting) return "depth-color: CONNECTING";
  if (depthStatus_.state == State::Stale || depthStatus_.state == State::Error) {
    return "depth-color: STALE";
  }
  return std::string();
}

void App::updateStatuses(double now) {
  // Capture-layer health is reported through SourceStatus::detail so a failure
  // is visible in the window, not only on the console.  Without this a device
  // that opens but never delivers a frame looked exactly like "still starting".
  if (colorCapture_ != nullptr) {
    const CaptureStats capture = colorCapture_->stats();
    if (capture.ok == 0 && !capture.detail.empty()) {
      colorStatus_.detail = capture.detail;
    } else if (capture.ok == 0) {
      const NegotiatedFormat format = colorCapture_->negotiated();
      if (format.valid) {
        char text[128];
        std::snprintf(text, sizeof(text), "opened %s %ux%u, no frames yet (fails=%lld)",
                      format.subtype.c_str(), format.width, format.height, capture.fail);
        colorStatus_.detail = text;
      }
    } else if (!capture.detail.empty()) {
      // Once frames flow, any lingering capture-level complaint is the real
      // state (e.g. a mid-stream format change) and must stay visible.
      colorStatus_.detail = capture.detail;
    } else if (colorStatus_.detail.rfind("opened ", 0) == 0 ||
               colorStatus_.detail.rfind("cannot ", 0) == 0) {
      colorStatus_.detail.clear();
    }
  }
  if (depthCapture_ != nullptr) {
    const CaptureStats capture = depthCapture_->stats();
    if (capture.ok == 0 && !capture.detail.empty()) {
      depthStatus_.detail = capture.detail;
    } else if (capture.ok == 0) {
      const NegotiatedFormat format = depthCapture_->negotiated();
      if (format.valid) {
        char text[128];
        std::snprintf(text, sizeof(text), "opened %s %ux%u, no frames yet (fails=%lld)",
                      format.subtype.c_str(), format.width, format.height, capture.fail);
        depthStatus_.detail = text;
      }
    } else if (!capture.detail.empty()) {
      depthStatus_.detail = capture.detail;
    } else if (depthStatus_.detail.rfind("opened ", 0) == 0 ||
               depthStatus_.detail.rfind("cannot ", 0) == 0) {
      depthStatus_.detail.clear();
    }
  }

  // IMU measures its own rate where the samples arrive.
  if (imu_ != nullptr) {
    refreshImuStatus(&imuStatus_, imu_->lastOk(), imu_->frames(), now, cfg_.staleImu);
    // Repeat the missing-calibration warning.  prepare() already printed it once
    // at start-up, but a single line scrolls away among the frame logs and the
    // operator then assumes the accelerometer bias was zero and fine.
    if ((imu_->calibrationMissing() || imu_->calibrationSkipped()) &&
        now - lastCalWarn_ >= kCalWarnIntervalS) {
      lastCalWarn_ = now;
      imu_->printCalibrationWarning();
    }
  }

  // Detect a recovered video source and re-arm the pairing state.
  //
  // refreshVideoStatus() runs inside the update*Mode() functions, so by now both
  // states describe the CURRENT round.  A transition back to Ok from anything
  // else means the stream was interrupted and has resumed; the frames queued
  // before the interruption are useless (their partners are gone) and the
  // tracker's learned offset may belong to a different boot of the pipeline.
  //
  // This runs BEFORE the sync update of the next round, so the recovered stream's
  // first frames are paired from a clean slate instead of against a half-drained
  // queue.  Without it the outage was permanent - see resyncAfterOutage().
  if (colorStatus_.state != lastColorState_) {
    if (colorStatus_.state == State::Ok && lastColorState_ != State::Connecting) {
      resyncAfterOutage("colour stream recovered");
    }
    lastColorState_ = colorStatus_.state;
  }
  if (depthStatus_.state != lastDepthState_) {
    // Only a transition INTO Ok from a stream that had already produced frames
    // counts as a recovery.  CONNECTING is the start-up state and must not
    // trigger a resync, or every first frame would discard the queue it just
    // filled.
    if (depthStatus_.state == State::Ok && depthOutage_) {
      resyncAfterOutage("depth stream recovered");
      depthOutage_ = false;
    }
    lastDepthState_ = depthStatus_.state;
  }

  for (SourceStatus* status : statuses_) {
    if (status == &imuStatus_) {
      // The IMU rate is measured from the local monotonic clock and the sample
      // counter, NOT from the device timestamps: this board reports
      // microseconds where the ported defaults assume nanoseconds, which printed
      // 399648 fps.  It must also not go through updateFps(), whose window
      // samples this UI loop and would report the loop cadence as the rate.
      if (imu_ != nullptr) {
        updateImuFps(status, &imuFps_, now, imu_->frames());
      }
      resetFpsIfStale(status, &imuFps_, now, cfg_.staleImu * 4.0);
      transitions_.log(*status);
      continue;
    }

    FpsState* state = nullptr;
    const std::vector<double>* pts = nullptr;
    if (status == &colorStatus_) {
      state = &colorFps_;
      pts = &colorPtsThisRound_;
    } else {
      state = &depthFps_;
      pts = &depthPtsThisRound_;
    }

    // Feed every delta in arrival order, then publish the (smoothed) median.
    double previous = state->lastPts.value_or(0.0);
    const bool hadPrevious = state->lastPts.has_value();
    for (double value : *pts) {
      if (hadPrevious && value > previous) observePtsDelta(state, value - previous);
      previous = value;
      state->lastPts = value;
    }
    updateFps(status, state, now, std::nullopt);
    resetFpsIfStale(status, state, now, status == &colorStatus_ ? cfg_.staleColor * 4.0
                                                               : cfg_.staleDepth * 4.0);
    transitions_.log(*status);
  }
  // Consumed; refilled next round.
  colorPtsThisRound_.clear();
  depthPtsThisRound_.clear();
}

// ---------------------------------------------------------------------------
// One UI frame
// ---------------------------------------------------------------------------
void App::uiFrame(double now) {
  lastRoundStart_ = monotonicSeconds();
  decodeAccumMs_ = 0.0;
  canvas_.clear();
  if (!layout_.gridMode) {
    const Bgr border = kColorBorder;
    const cv::Scalar line(border.b, border.g, border.r);
    cv::line(canvas_.image(), cv::Point(kColorW, 0), cv::Point(kColorW, kColorH), line, 1);
    cv::line(canvas_.image(), cv::Point(kColorW, kDepthH), cv::Point(kCanvasW, kDepthH), line,
             1);
  }

  // Colour intake.
  if (colorCapture_ != nullptr) {
    drainBuffer_.clear();
    colorCapture_->drain(&drainBuffer_, 64);
    for (const RawSample& sample : drainBuffer_) rememberColorFrame(sample);
    drainBuffer_.clear();
  }

  // Depth intake.
  if (depthCapture_ != nullptr && cfg_.sync == "pts") {
    drainBuffer_.clear();
    depthCapture_->drain(&drainBuffer_, 64);
    for (const RawSample& sample : drainBuffer_) rememberDepthFrame(sample);
    drainBuffer_.clear();
  }

  if (colorCapture_ != nullptr) updateColorSyncMode(now);
  if (depthCapture_ != nullptr) {
    if (cfg_.sync == "pts") {
      // The sync path also needs the depth VISUAL, which requires decoding the
      // depth sample the tracker just handed back.
      updateDepthSyncMode(now);
    } else {
      updateDepthLatestMode(now);
    }
  }
  // Free every payload whose queue entry has already been consumed.  This has to
  // run on BOTH paths and AFTER the pairing attempt, because the pairing is what
  // removes entries from the queues; doing it inside the push helpers (where it
  // used to live) missed every frame that actually paired.  See trimStores().
  trimStores();

  // Watchdog: rescue a capture thread wedged inside ReadSample().
  //
  // A UVC device that stops emitting frames without reporting an error leaves the
  // read call blocked forever: stats.fail stays 0, reopenCount stays 0, and the
  // queue simply stops growing.  Observed on this board as "depth froze at frame
  // 125 with zero errors while the device had been fine seconds earlier".
  //
  // The trigger is time since the last frame, NOT the state name, because the
  // state only follows what the counters say - and the counters are exactly what
  // goes quiet in this failure mode.
  if (colorCapture_ != nullptr) watchdogCapture(colorCapture_.get(), "colour");
  if (depthCapture_ != nullptr) watchdogCapture(depthCapture_.get(), "depth");
  // Finish any rescue started above.  Kept separate from the watchdog so a rescue
  // in progress is polled on EVERY round, not only when the source is still silent
  // - the whole point is to notice the moment frames come back.
  if (colorCapture_ != nullptr) colorCapture_->pollReopen();
  if (depthCapture_ != nullptr) depthCapture_->pollReopen();
  updateStatuses(now);

  drawStarted_ = monotonicSeconds();
  drawColorPanel(now);
  drawDepthPanel(now);
  drawImuPanel(now);
  drawStatusBar(canvas_.image(), {colorStatus_, depthStatus_, imuStatus_}, syncBarText(),
                depthBarText(), layout_.statusRoi, kStatusHint);
  lastDrawMs_ = (monotonicSeconds() - drawStarted_) * 1000.0;
  lastDecodeMs_ = decodeAccumMs_;

  // --debug: one line per rendered frame, printing the stamps of the three
  // things ACTUALLY on screen right now.
  //
  //   mode  six(6-cam)  eye(stereo)  dep  imu  dep-six  imu-six
  //
  // `dep-six` is the number to read: 0 means the depth map on screen belongs to
  // the 6-cam capture on screen.  `imu-six` is the same question for the IMU and
  // should stay within half an IMU sample interval.
  //
  // `six - eye` is still printed so the two modules' stamp gap stays visible;
  // it is a fixed board property (~99 ms) and must not change with any option.
  if (cfg_.debug) {
    const CaptureStats depthStats =
        depthCapture_ != nullptr ? depthCapture_->stats() : CaptureStats{};
    const long long mos = hasColorPts_ ? static_cast<long long>(lastColorPtsUs_) : -1;
    const long long eye = hasStereoPts_ ? static_cast<long long>(lastStereoPtsUs_) : -1;
    const long long dep = hasDepthPts_ ? static_cast<long long>(lastDepthPtsUs_) : -1;
    const long long imu = hasSyncedImu_ ? static_cast<long long>(syncedImu_.timestampUs) : -1;
    // The queue/store sizes are what make a stall diagnosable.  A frozen picture
    // has several very different causes and the stamps alone cannot tell them
    // apart:
    //
    //   cq/dq  growing without bound -> the renderer, not the source, is behind
    //   cq==0 or dq==0             -> that source stopped delivering frames
    //   cs/ds  > 8                 -> the stores are not being trimmed (leak)
    //   cq>0, dq>0, no pair        -> the two streams are out of step; the raw
    //                                 gap is outside the accepted window
    //
    // Without these counters "STALE" and "no pair" look identical on screen.
    std::printf(
        "debug %-7s six=%8lld eye=%8lld dep=%8lld imu=%8lld dep-six=%+7lld "
        "imu-six=%+8lld six-eye=%+7lld "
        "cq=%zu dq=%zu cs=%zu ds=%zu st=%s/%s drop=%d "
        "dt=%6.1fms dec=%5.1f draw=%5.1f show=%5.1f "
        "din=%lld hdr=%lld ts=%lld drp=%lld "
        "dok=%lld dfail=%lld droe=%d\n",
        cfg_.sync == "pts" ? "sync" : "off", mos, eye, dep, imu,
        (dep >= 0 && mos >= 0) ? dep - mos : 0,
        (imu >= 0 && mos >= 0) ? imu - mos : 0,
        (mos >= 0 && eye >= 0) ? mos - eye : 0,
        colorQueue_.size(), depthQueue_.size(), colorStore_.size(), depthStore_.size(),
        stateName(colorStatus_.state), stateName(depthStatus_.state), depthDropRemaining_,
        lastRoundMs_, lastDecodeMs_, lastDrawMs_, lastShowMs_,
        depthIntakeSeen_, depthRejectedNoHeader_, depthRejectedNoStamp_,
        depthDroppedByDrop_, depthStats.ok, depthStats.fail, depthStats.reopenCount);
    std::fflush(stdout);
  }

  // --keep-mosaic N: write the Nth colour JPEG of the run at NATIVE resolution.
  //
  // The board burns `seq=... pts=... ms` into the bottom-left of every tile, and
  // whether those six values agree decides what the mosaic's single
  // `timestamp_us` even means.  Reading them off the 1280x720 canvas is
  // guesswork because the scale factor is ~2.25x; the native frame is legible.
  if (cfg_.keepMosaic > 0 && colorFrameCount_ == cfg_.keepMosaic) {
    const auto it = colorStore_.find(lastShownColorSeq_);
    if (it != colorStore_.end()) {
      const std::string path = "mosaic_native.jpg";
      std::ofstream out(path, std::ios::binary);
      out.write(reinterpret_cast<const char*>(it->second.jpeg.data()),
                static_cast<std::streamsize>(it->second.jpeg.size()));
      out.close();
      std::printf("wrote %s (%zu bytes, native mosaic)\n", path.c_str(),
                  it->second.jpeg.size());
      std::fflush(stdout);
    }
  }

  // Present.
  cv::Mat display = canvas_.image();
  cv::Mat scaled;
  if (std::fabs(cfg_.displayScale - 1.0) > 1e-6) {
    cv::resize(canvas_.image(), scaled,
               cv::Size(static_cast<int>(layout_.canvasW * cfg_.displayScale),
                        static_cast<int>(layout_.canvasH * cfg_.displayScale)),
               0.0, 0.0, cv::INTER_AREA);
    display = scaled;
  }

  const double showStart = monotonicSeconds();
  if (loop_ == 0) {
    cv::namedWindow(kWindowTitle, cv::WINDOW_NORMAL);
    cv::resizeWindow(kWindowTitle, static_cast<int>(layout_.canvasW * cfg_.displayScale),
                     static_cast<int>(layout_.canvasH * cfg_.displayScale));
  }
  cv::imshow(kWindowTitle, display);

  const int key = cv::waitKey(1) & 0xFF;
  lastShowMs_ = (monotonicSeconds() - showStart) * 1000.0;
  // The whole round, measured here so the --debug line printed above it belongs
  // to the PREVIOUS round (one frame of lag, which is fine for spotting a
  // persistent stall).
  lastRoundMs_ = (monotonicSeconds() - lastRoundStart_) * 1000.0;
  if (key == 'q' || key == 27) {
    running_ = false;
  } else if (key == 's') {
    char name[64];
    std::time_t nowClock = std::time(nullptr);
    std::tm local = {};
#if defined(_WIN32)
    localtime_s(&local, &nowClock);
#else
    localtime_r(&nowClock, &local);
#endif
    std::strftime(name, sizeof(name), "teleop_%Y%m%d_%H%M%S.png", &local);
    cv::imwrite(name, canvas_.image());
    std::printf("saved %s\n", name);
    std::fflush(stdout);
  }

  ++loop_;
  if (cfg_.maxFrames > 0 && loop_ >= cfg_.maxFrames) {
    // Save the last frame so a headless run can be inspected.  Without this a
    // "--max-frames 90" smoke test proves nothing about what was drawn.
    const char* path = "last_frame.png";
    if (cv::imwrite(path, canvas_.image())) {
      std::printf("saved %s (%dx%d)\n", path, canvas_.image().cols, canvas_.image().rows);
    } else {
      std::printf("could not write %s\n", path);
    }
    std::fflush(stdout);
    running_ = false;
  }
}

int App::run() {
  canvas_.reset(layout_.canvasW, layout_.canvasH, kColorBackground);

  std::printf("%s\n", describeLayout(layout_).c_str());
  std::printf("keys: q / Esc quit, s save the canvas as PNG\n");
  std::fflush(stdout);

  setupSources();

  const double period = 1.0 / kDefaultUiHz;
  while (running_) {
    const double now = monotonicSeconds();
    uiFrame(now);

    // Cap the UI at 60 Hz; video is 30 fps and IMU is ~120 Hz.
    const double elapsed = monotonicSeconds() - now;
    if (elapsed < period) {
      std::this_thread::sleep_for(std::chrono::duration<double>(period - elapsed));
    }
  }

  shutdownSources();
  cv::destroyAllWindows();
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  da::Config cfg;
  std::string error;
  if (!da::parseConfig(argc, argv, &cfg, &error)) {
    std::fputs(error.c_str(), stderr);
    std::fputc('\n', stderr);
    return 2;
  }
  if (!da::validateConfig(cfg, &error)) {
    std::fprintf(stderr, "%s\n", error.c_str());
    return 2;
  }

  if (cfg.sync == "pts") {
    // The C++ build needs no FFmpeg, but keep the Python contract: --sync pts
    // requires colour.
    if (cfg.noColor) {
      std::fputs("--sync pts requires color; remove --no-color\n", stderr);
      return 2;
    }
  }

  // --list-devices / --probe exit before any window is created, so they can be
  // run over a remote shell.
  const int diagnosticResult = runDiagnostics(cfg);
  if (diagnosticResult != 0) return diagnosticResult == 1 ? 0 : diagnosticResult;

  App app(cfg);
  return app.run();
}
