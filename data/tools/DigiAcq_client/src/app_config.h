// Command-line configuration, equivalent to build_arg_parser() in
// python_ref/DigiAcq_client.py.  Defaults are copied verbatim; changing one
// here without changing the Python side breaks the golden-data comparison.
#pragma once

#include <string>

namespace da {

struct Config {
  bool noColor = false;
  bool noDepth = false;
  bool noImu = false;
  std::string sync = "off";  // "off" | "pts"

  int colorIndex = 0;
  bool colorIndexAuto = true;
  std::string colorDevice = "UVC Camera";
  int colorDeviceNumber = 0;
  std::string ffmpeg;  // empty = resolve next to the exe, then PATH
  int depthIndex = 1;
  bool depthIndexAuto = true;
  std::string backend = "msmf";  // "dshow" | "msmf" | "any"
  int colorCount = 8;
  int colorWidth = 0;   // 0 = keep the device's native size
  int colorHeight = 0;
  int depthWidth = 640;
  int depthHeight = 384;
  int fps = 30;
  double workerPollInterval = 0.01;
  int maxReadFailures = 120;

  std::string imuPort;
  std::string imuDevice = "bmi088";  // "bmi088" | "scs3302"
  std::string imuBus = "i2c";        // "i2c" | "spi"
  int baud = 921600;
  int readSize = 4096;
  double sampleHz = 0.0;  // 0 = derive from the device
  int accRange = 3;
  int gyroRange = 2000;
  double scs3302AccRange = 16.0;
  double scs3302GyroRange = 1000.0;
  std::string calibrationFile = "imu_calibration.json";
  bool noCalibration = false;
  // Which axis pointed along gravity during calibration.  Only used to print the
  // exact command in the "no calibration file" warning - the viewer never runs
  // the calibration itself.
  std::string accGravityAxis = "+z";
  std::string ahrs = "mahony";  // "none" | "mahony" | "madgwick"
  double ahrsKp = 1.0;
  double ahrsBeta = 0.08;
  double imuTsScale = 0.0;
  double imuTsOffsetUs = 0.0;
  std::string imuInvertAxis = "none";  // "none" | "x" | "y" | "z"
  // Fixed installation offset: how far the IMU is rotated about the vertical axis
  // relative to how the board is actually held.  Degrees, any value; 90 and -90
  // are the useful ones because they EXCHANGE the X and Y axes.
  //
  // WHY THIS EXISTS INSTEAD OF A FLIP FLAG.  If an operator tilts the board about
  // its physical X and the panel responds on Y (and vice versa), the two axes are
  // swapped.  --imu-flip-axes cannot express that: negating an angle only changes
  // its sign, it never exchanges two axes.  A swap also has determinant -1 and is
  // therefore not a rotation at all, so it has to be realised as a rotation about
  // the remaining (vertical) axis - which is exactly this parameter.
  //
  // WHY -90 AND NOT +90.  Both exchange the axes, but with opposite signs:
  //
  //     rotZ(+90)  sensor X tilt -> pitch +20    sensor Y tilt -> roll -20
  //     rotZ(-90)  sensor X tilt -> pitch -20    sensor Y tilt -> roll +20
  //
  // -90 is the one that matches the hardware.  It is also EXACTLY equivalent to
  // rotZ(+90) plus --imu-flip-axes x,y (verified over 150 attitudes, max quaternion
  // difference 1.4e-15), so the sign correction is expressed as a single pure
  // rotation instead of a rotation plus two angle negations.  One knob that is
  // physically meaningful beats three that partly cancel.
  //
  // The rotation is about Z only, so the vertical axis is untouched and the Z-up
  // drawing convention still holds.
  double imuMountRotDeg = -90.0;
  // Display-frame mirroring, comma-separated subset of x/y/z.  The letters name
  // PANEL angles: x negates roll, y negates pitch, z negates yaw.
  //
  // Default "none": with a correct mount there is nothing left to negate.  Set it
  // only after confirming the axis ASSIGNMENT first, because a wrong mount makes
  // every sign look wrong and sends you chasing flips forever.
  std::string imuFlipAxes = "none";
  double imuHistoryMs = 3000.0;
  double matchMaxUs = 50000.0;
  double depthMax = 2048.0;
  double depthSyncThresholdUs = 16666.0;
  // How many depth frames to discard at the START of --sync pts before the
  // pairing queue is filled.
  //
  // HISTORY: this existed because the depth stamps ran ~99 ms behind the mosaic's
  // 6-cam stamps, so skipping frames lined the two sequences up.
  //
  // The current board firmware stamps all three streams on ONE time base
  // (measured: six-eye == 0, six-depth ~= -1015 us), so the skip no longer
  // changes the pairing result - measured identical medians at 0, 3 and 6.
  //
  // The default stays at the historical 3 because that is the configuration the
  // operator has field-verified; 0 is only a 100 ms start-up saving and is not
  // worth changing behaviour on a board that is working.  Pass --depth-drop 0 to
  // skip it, or a higher value if a board ever reintroduces the offset.
  int depthSyncDropFrames = 3;

  double staleColor = 1.0;
  double staleDepth = 1.0;
  double staleImu = 0.25;
  double displayScale = 1.0;
  long long maxFrames = 0;

  // Diagnostics (not present in the Python build; it had --probe-indices only).
  //   --list-devices      dump every UVC device and its native formats, then exit
  //   --probe             open the configured devices single-threaded, report
  //                       what actually arrives, then exit
  //   --probe-samples N   samples to read per device in --probe (default 10)
  //   --list-com-ports    list existing COM ports, then exit
  //   --imu-probe SEC     open the IMU port, read SEC seconds, report, then exit
  //   --pts-probe SEC     dump colour/depth timestamps side by side, then exit
  //   --pts-probe-raw     with --pts-probe: emit raw "C seq arrival canvas stereo"
  //                       / "D seq arrival depth" records instead of the aligned
  //                       table, so the caller can pair by TIMESTAMP rather than
  //                       by arrival order
  //   --depth-probe SEC   watch the raw depth stream for SEC seconds and report
  //                       per-frame health: arrival interval, byte size, RVLD
  //                       header validity, payload integrity, decode success and
  //                       the depth value range.  This answers "is the board
  //                       sending anything, and if so what is wrong with it?" -
  //                       a question the viewer cannot answer because it hides
  //                       everything behind one STALE/OK state.
  //   --stream-probe SEC  watch colour, depth and IMU AT THE SAME TIME and report
  //                       the arrival rate of each, plus the gaps.  This is the
  //                       tool for "the whole picture froze": when all three stop
  //                       together the cause is shared (USB, power, host starvation)
  //                       and when they stop independently it is per-stream.
  //   --debug             print per-frame diagnostics to the console
  bool listDevices = false;
  bool probe = false;
  int probeSamples = 10;
  bool listComPorts = false;
  int imuProbeSeconds = 0;
  int ptsProbeSeconds = 0;
  bool ptsProbeRaw = false;
  int depthProbeSeconds = 0;
  int streamProbeSeconds = 0;
  // --imu-axis-probe SEC: measure, rather than assume, which panel angle each
  // physical rotation drives and with what sign.
  //
  // Reasoning about the axis names has produced two wrong fixes in a row, because
  // applyMount() rotates the sensor frame so "board Y" and "panel pitch" are not the
  // same thing.  This probe correlates the raw gyro against the rate of change of
  // the DISPLAYED roll/pitch/yaw, so the mapping and its sign come out of the data.
  int imuAxisProbeSeconds = 0;
  // --show-deltas: put the two source residuals on the status bar.
  //
  // This is the ONLY switch for them, and it is independent of --sync.  Those
  // numbers (imu-color and depth-color) exist to answer "how do the streams
  // relate", which is a display question, not a pairing one.  Tying them to
  // --sync pts meant that turning pairing off silently removed the evidence,
  // which is exactly when a clock offset or a stalled source is easiest to spot.
  //
  // The MEANING still depends on the mode and the operator has to read it
  // accordingly: with --sync pts the value is a matched residual and sits near
  // zero; on its own it is the gap between newest stamps of each source and
  // includes the natural frame stagger.
  bool showDeltas = false;
  bool debug = false;  // --keep-mosaic N: write the Nth colour JPEG at native resolution to
  // mosaic_native.jpg.  The board burns each tile's own pts into the picture and
  // those numbers are unreadable after the ~2.25x downscale to the canvas.
  int keepMosaic = 0;
  // Derived helpers, mirroring the Python expressions.
  bool depthEnabled() const { return !noDepth; }
  bool imuEnabled() const { return !noImu && !imuPort.empty(); }
  bool flipX() const;
  bool flipY() const;
  bool flipZ() const;
  int invertAxisIndex() const;  // -1 = none
};

// Parses argv (argv[0] is the program name and is ignored).
// Returns false and fills `error` on a malformed value or an unknown option,
// mirroring argparse's exit code 2 path.
bool parseConfig(int argc, const char* const* argv, Config* out, std::string* error);

// Validation performed by main() before any device is opened.
bool validateConfig(const Config& cfg, std::string* error);

// Help text shown by --help (ASCII only, like the Python build).
const char* usageText();

}  // namespace da
