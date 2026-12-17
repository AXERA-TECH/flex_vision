// Shared constants and small value types.
//
// Every number here is a 1:1 copy of the tested Python reference
// (python_ref/DigiAcq_client.py and python_ref/_sync_mode.py) so the C++ build
// renders and pairs exactly like it.
#pragma once

#include <cstdint>
#include <string>

namespace da {

// The window title must stay pure ASCII: OpenCV hands it to the OS through the
// ANSI code page, so CJK text arrives as mojibake on a Chinese Windows install.
inline constexpr const char* kWindowTitle = "DigiAcq Client";

// Canvas / panel geometry.
inline constexpr int kCanvasW = 1920;
inline constexpr int kCanvasH = 760;
inline constexpr int kColorW = 1280;
inline constexpr int kColorH = 720;
inline constexpr int kDepthW = 640;
inline constexpr int kDepthH = 384;
inline constexpr int kImuW = 640;
inline constexpr int kImuH = 336;
inline constexpr int kStatusH = 40;
inline constexpr int kGridW = 1920;
inline constexpr int kGridH = 1080;

// Hershey fonts are proportional, so these fields are anchored at fixed x
// positions instead of being padded to a column.
//
// The bar is 1920 px wide.  Layout, left to right:
//   [0..750)    three source blocks (name + state + fps + drop), 250 px each
//   760         imu-color residual
//   1030        depth-color residual
//   right        hint text, right-aligned
//
// 250 px per source block is what "DEPTH OK 30.0fps drop12%" needs at scale
// 0.55; the earlier 196 px slots let the depth text overrun into the IMU block.
inline constexpr int kStatusSyncX = 760;
inline constexpr int kStatusDepthX = 1030;

// Half a frame.  The mosaic and the depth map of one capture are latched by
// different subsystems and differ by a steady -1008us, so the previous 1000us
// window rejected every pair.
inline constexpr double kDepthPtsThresholdUs = 16666.0;
// Repeat interval for the missing-calibration warning (the first is immediate).
inline constexpr double kCalWarnIntervalS = 60.0;
// How long the mosaic may hold its frame while depth catches up.
inline constexpr double kPairHoldS = 0.25;

// Capture watchdog.  ReadSample() can block indefinitely on a UVC device that
// stops emitting frames without an error; nothing in the HRESULT path reports it,
// so the only usable signal is "how long since the last frame".
//
// 2.0 s is ~60 missed frames at 30 fps: long enough that a normal scheduling
// hiccup never trips it, short enough that an operator notices the recovery
// rather than the freeze.  The cooldown keeps a genuinely unplugged device from
// being reopened on every UI round.
inline constexpr double kWatchdogSilentS = 2.0;
inline constexpr double kWatchdogCooldownS = 3.0;
// RVLD carries disparity in Q4 fixed point: 0..128 px * 16 = 0..2048.
inline constexpr double kDepthDisparityMax = 2048.0;

inline constexpr int kFpsPtsSamples = 32;
inline constexpr int kFpsWinSamples = 240;
inline constexpr double kDropAlertRatio = 1.5;
inline constexpr int kDropAlertMin = 3;
inline constexpr int kFpsMinSamples = 8;
// Nominal sensor rate, used as the reference period for the drop indicator.
//
// The board triggers both video streams at 30 Hz, so any interval meaningfully
// longer than 1/30 s is a genuine lost frame.  Measuring against this constant
// instead of the window median is what stops the indicator from latching: a self-
// referential threshold rose along with the stalls and could never clear.
inline constexpr double kNominalFps = 30.0;

// Board geometry fingerprints (uvc.0 = colour mosaic, uvc.1 = depth carrier).
inline constexpr unsigned kBoardColorW = 2880;
inline constexpr unsigned kBoardColorH = 2160;
inline constexpr unsigned kBoardDepthW = 640;
inline constexpr unsigned kBoardDepthH = 384;
inline constexpr int kProbeMaxIndex = 8;

// Full YUY2 frame the depth node is expected to deliver.
inline constexpr int kDepthFrameBytes = kDepthW * kDepthH * 2;

// The Python UI loop sleeps to keep the loop at 60 Hz (video is 30 fps).
inline constexpr double kDefaultUiHz = 60.0;

// Monotonic clock, equivalent to time.monotonic().
double monotonicSeconds();

struct Rect {
  int x = 0;
  int y = 0;
  int w = 0;
  int h = 0;
};

struct Bgr {
  uint8_t b = 0;
  uint8_t g = 0;
  uint8_t r = 0;
};

inline constexpr Bgr kColorBackground{24, 24, 24};
inline constexpr Bgr kColorPanelBg{32, 32, 32};
inline constexpr Bgr kColorBorder{70, 70, 70};
inline constexpr Bgr kColorText{230, 230, 230};
inline constexpr Bgr kColorTextDim{150, 150, 150};
inline constexpr Bgr kColorStateBarBg{18, 18, 18};

enum class State { Disabled, Connecting, Ok, Stale, Offline, Error };

const char* stateName(State state);
Bgr stateColor(State state);

// One panel's health, mirroring the Python SourceStatus dataclass.
struct SourceStatus {
  std::string name;
  State state = State::Disabled;
  std::string detail;
  double lastUpdate = 0.0;  // monotonic seconds
  long long frames = 0;
  double fps = 0.0;
  // >0 while the source is dropping samples faster than kDropAlertRatio.
  double dropPct = 0.0;
};

}  // namespace da
