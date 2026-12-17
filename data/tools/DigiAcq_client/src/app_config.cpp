#include "app_config.h"

#include <cerrno>
#include <cstdlib>
#include <set>

namespace da {
namespace {

bool parseLong(const std::string& text, long long* out) {
  if (text.empty()) return false;
  errno = 0;
  char* end = nullptr;
  const long long value = std::strtoll(text.c_str(), &end, 10);
  if (errno != 0 || end == nullptr || *end != '\0') return false;
  *out = value;
  return true;
}

bool parseDouble(const std::string& text, double* out) {
  if (text.empty()) return false;
  errno = 0;
  char* end = nullptr;
  const double value = std::strtod(text.c_str(), &end);
  if (errno != 0 || end == nullptr || *end != '\0') return false;
  *out = value;
  return true;
}

bool oneOf(const std::string& value, const std::set<std::string>& allowed) {
  return allowed.count(value) != 0;
}

// Split "x,y" into the subset of {x,y,z} present, ignoring anything else -
// exactly what the Python comprehension does.
void parseFlipAxes(const std::string& text, bool* fx, bool* fy, bool* fz) {
  *fx = *fy = *fz = false;
  size_t start = 0;
  while (start <= text.size()) {
    size_t comma = text.find(',', start);
    if (comma == std::string::npos) comma = text.size();
    const std::string token = text.substr(start, comma - start);
    if (token == "x") *fx = true;
    if (token == "y") *fy = true;
    if (token == "z") *fz = true;
    start = comma + 1;
  }
}

struct FlipAxes {
  bool x = false;
  bool y = false;
  bool z = false;
};

FlipAxes parseFlipAxes(const std::string& text) {
  FlipAxes axes;
  parseFlipAxes(text, &axes.x, &axes.y, &axes.z);
  return axes;
}

}  // namespace

bool Config::flipX() const { return parseFlipAxes(imuFlipAxes).x; }
bool Config::flipY() const { return parseFlipAxes(imuFlipAxes).y; }
bool Config::flipZ() const { return parseFlipAxes(imuFlipAxes).z; }

int Config::invertAxisIndex() const {
  if (imuInvertAxis == "x") return 0;
  if (imuInvertAxis == "y") return 1;
  if (imuInvertAxis == "z") return 2;
  return -1;
}

bool parseConfig(int argc, const char* const* argv, Config* out, std::string* error) {
  Config cfg;
  auto fail = [&](const std::string& message) {
    if (error) *error = message;
    return false;
  };

  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    std::string inlineValue;
    bool hasInlineValue = false;
    if (arg.rfind("--", 0) == 0) {
      const size_t eq = arg.find('=');
      if (eq != std::string::npos) {
        inlineValue = arg.substr(eq + 1);
        arg = arg.substr(0, eq);
        hasInlineValue = true;
      }
    } else {
      return fail("unrecognised argument: " + arg);
    }

    auto takeValue = [&](std::string* dest) {
      if (hasInlineValue) {
        *dest = inlineValue;
        return true;
      }
      if (i + 1 >= argc) {
        if (error) *error = arg + " expects a value";
        return false;
      }
      *dest = argv[++i];
      return true;
    };
    auto takeLong = [&](long long* dest) {
      std::string text;
      if (!takeValue(&text)) return false;
      if (!parseLong(text, dest)) {
        if (error) *error = arg + ": invalid integer '" + text + "'";
        return false;
      }
      return true;
    };
    auto takeDouble = [&](double* dest) {
      std::string text;
      if (!takeValue(&text)) return false;
      if (!parseDouble(text, dest)) {
        if (error) *error = arg + ": invalid number '" + text + "'";
        return false;
      }
      return true;
    };
    auto takeChoice = [&](const std::set<std::string>& allowed, std::string* dest,
                          const char* expectation) {
      std::string text;
      if (!takeValue(&text)) return false;
      if (!oneOf(text, allowed)) {
        if (error) *error = arg + ": " + expectation;
        return false;
      }
      *dest = text;
      return true;
    };

    if (arg == "--help" || arg == "-h") {
      if (error) *error = usageText();
      return false;
    }

    if (arg == "--no-color") {
      cfg.noColor = true;
    } else if (arg == "--no-depth") {
      cfg.noDepth = true;
    } else if (arg == "--no-imu") {
      cfg.noImu = true;
    } else if (arg == "--sync") {
      if (!takeChoice({"off", "pts"}, &cfg.sync, "choose off or pts")) return false;
    } else if (arg == "--color-index") {
      long long v = 0;
      if (!takeLong(&v)) return false;
      cfg.colorIndex = static_cast<int>(v);
    } else if (arg == "--color-index-auto") {
      cfg.colorIndexAuto = true;
    } else if (arg == "--no-color-index-auto") {
      cfg.colorIndexAuto = false;
    } else if (arg == "--color-device") {
      if (!takeValue(&cfg.colorDevice)) return false;
    } else if (arg == "--color-device-number") {
      long long v = 0;
      if (!takeLong(&v)) return false;
      cfg.colorDeviceNumber = static_cast<int>(v);
    } else if (arg == "--ffmpeg") {
      if (!takeValue(&cfg.ffmpeg)) return false;
    } else if (arg == "--depth-index") {
      long long v = 0;
      if (!takeLong(&v)) return false;
      cfg.depthIndex = static_cast<int>(v);
    } else if (arg == "--depth-index-auto") {
      cfg.depthIndexAuto = true;
    } else if (arg == "--no-depth-index-auto") {
      cfg.depthIndexAuto = false;
    } else if (arg == "--backend") {
      if (!takeChoice({"dshow", "msmf", "any"}, &cfg.backend, "choose dshow, msmf or any")) {
        return false;
      }
    } else if (arg == "--color-count") {
      long long v = 0;
      if (!takeLong(&v)) return false;
      cfg.colorCount = static_cast<int>(v);
    } else if (arg == "--color-width") {
      long long v = 0;
      if (!takeLong(&v)) return false;
      cfg.colorWidth = static_cast<int>(v);
    } else if (arg == "--color-height") {
      long long v = 0;
      if (!takeLong(&v)) return false;
      cfg.colorHeight = static_cast<int>(v);
    } else if (arg == "--depth-width") {
      long long v = 0;
      if (!takeLong(&v)) return false;
      cfg.depthWidth = static_cast<int>(v);
    } else if (arg == "--depth-height") {
      long long v = 0;
      if (!takeLong(&v)) return false;
      cfg.depthHeight = static_cast<int>(v);
    } else if (arg == "--fps") {
      long long v = 0;
      if (!takeLong(&v)) return false;
      cfg.fps = static_cast<int>(v);
    } else if (arg == "--worker-poll-interval") {
      if (!takeDouble(&cfg.workerPollInterval)) return false;
    } else if (arg == "--max-read-failures") {
      long long v = 0;
      if (!takeLong(&v)) return false;
      cfg.maxReadFailures = static_cast<int>(v);
    } else if (arg == "--imu-port") {
      if (!takeValue(&cfg.imuPort)) return false;
    } else if (arg == "--imu-device") {
      if (!takeChoice({"bmi088", "scs3302"}, &cfg.imuDevice, "choose bmi088 or scs3302")) {
        return false;
      }
    } else if (arg == "--imu-bus") {
      if (!takeChoice({"i2c", "spi"}, &cfg.imuBus, "choose i2c or spi")) return false;
    } else if (arg == "--baud") {
      long long v = 0;
      if (!takeLong(&v)) return false;
      cfg.baud = static_cast<int>(v);
    } else if (arg == "--read-size") {
      long long v = 0;
      if (!takeLong(&v)) return false;
      cfg.readSize = static_cast<int>(v);
    } else if (arg == "--sample-hz") {
      if (!takeDouble(&cfg.sampleHz)) return false;
    } else if (arg == "--acc-range") {
      long long v = 0;
      if (!takeLong(&v)) return false;
      if (v != 3 && v != 6 && v != 12 && v != 24) {
        return fail("--acc-range: choose 3, 6, 12 or 24");
      }
      cfg.accRange = static_cast<int>(v);
    } else if (arg == "--gyro-range") {
      long long v = 0;
      if (!takeLong(&v)) return false;
      if (v != 125 && v != 250 && v != 500 && v != 1000 && v != 2000) {
        return fail("--gyro-range: choose 125, 250, 500, 1000 or 2000");
      }
      cfg.gyroRange = static_cast<int>(v);
    } else if (arg == "--scs3302-acc-range") {
      if (!takeDouble(&cfg.scs3302AccRange)) return false;
    } else if (arg == "--scs3302-gyro-range") {
      if (!takeDouble(&cfg.scs3302GyroRange)) return false;
    } else if (arg == "--calibration-file") {
      if (!takeValue(&cfg.calibrationFile)) return false;
    } else if (arg == "--no-calibration") {
      cfg.noCalibration = true;
    } else if (arg == "--acc-gravity-axis") {
      if (!takeChoice({"+x", "-x", "+y", "-y", "+z", "-z"}, &cfg.accGravityAxis,
                      "choose +x, -x, +y, -y, +z or -z")) {
        return false;
      }
    } else if (arg == "--ahrs") {
      if (!takeChoice({"none", "mahony", "madgwick"}, &cfg.ahrs,
                      "choose none, mahony or madgwick")) {
        return false;
      }
    } else if (arg == "--ahrs-kp") {
      if (!takeDouble(&cfg.ahrsKp)) return false;
    } else if (arg == "--ahrs-beta") {
      if (!takeDouble(&cfg.ahrsBeta)) return false;
    } else if (arg == "--imu-ts-scale") {
      if (!takeDouble(&cfg.imuTsScale)) return false;
    } else if (arg == "--imu-ts-offset-us") {
      if (!takeDouble(&cfg.imuTsOffsetUs)) return false;
    } else if (arg == "--imu-invert-axis") {
      if (!takeChoice({"none", "x", "y", "z"}, &cfg.imuInvertAxis,
                      "choose none, x, y or z")) {
        return false;
      }
    } else if (arg == "--imu-flip-axes") {
      if (!takeValue(&cfg.imuFlipAxes)) return false;
    } else if (arg == "--imu-history-ms") {
      if (!takeDouble(&cfg.imuHistoryMs)) return false;
    } else if (arg == "--match-max-us") {
      if (!takeDouble(&cfg.matchMaxUs)) return false;
    } else if (arg == "--depth-max") {
      if (!takeDouble(&cfg.depthMax)) return false;
    } else if (arg == "--depth-sync-threshold-us") {
      if (!takeDouble(&cfg.depthSyncThresholdUs)) return false;
    } else if (arg == "--stale-color") {
      if (!takeDouble(&cfg.staleColor)) return false;
    } else if (arg == "--stale-depth") {
      if (!takeDouble(&cfg.staleDepth)) return false;
    } else if (arg == "--stale-imu") {
      if (!takeDouble(&cfg.staleImu)) return false;
    } else if (arg == "--display-scale") {
      if (!takeDouble(&cfg.displayScale)) return false;
    } else if (arg == "--max-frames") {
      long long v = 0;
      if (!takeLong(&v)) return false;
      cfg.maxFrames = v;
    } else if (arg == "--list-devices") {
      cfg.listDevices = true;
    } else if (arg == "--probe") {
      cfg.probe = true;
    } else if (arg == "--probe-samples") {
      long long v = 0;
      if (!takeLong(&v)) return false;
      cfg.probeSamples = static_cast<int>(v);
    } else if (arg == "--list-com-ports") {
      cfg.listComPorts = true;
    } else if (arg == "--imu-probe") {
      long long v = 0;
      if (!takeLong(&v)) return false;
      cfg.imuProbeSeconds = static_cast<int>(v);
    } else if (arg == "--pts-probe") {
      long long v = 0;
      if (!takeLong(&v)) return false;
      cfg.ptsProbeSeconds = static_cast<int>(v);
    } else if (arg == "--pts-probe-raw") {
      cfg.ptsProbeRaw = true;
    } else if (arg == "--depth-probe") {
      long long v = 0;
      if (!takeLong(&v)) return false;
      cfg.depthProbeSeconds = static_cast<int>(v);
    } else if (arg == "--stream-probe") {
      long long v = 0;
      if (!takeLong(&v)) return false;
      cfg.streamProbeSeconds = static_cast<int>(v);
    } else if (arg == "--imu-axis-probe") {
      long long v = 0;
      if (!takeLong(&v)) return false;
      cfg.imuAxisProbeSeconds = static_cast<int>(v);
    } else if (arg == "--imu-mount-rot") {
      long long v = 0;
      if (!takeLong(&v)) return false;
      cfg.imuMountRotDeg = static_cast<double>(v);
    } else if (arg == "--show-deltas") {
      cfg.showDeltas = true;
    } else if (arg == "--depth-drop") {
      long long v = 0;
      if (!takeLong(&v)) return false;
      cfg.depthSyncDropFrames = static_cast<int>(v);
    } else if (arg == "--keep-mosaic") {
      long long v = 0;
      if (!takeLong(&v)) return false;
      cfg.keepMosaic = static_cast<int>(v);
    } else if (arg == "--debug") {
      cfg.debug = true;
    } else {
      return fail("unrecognised argument: " + arg);
    }
  }

  *out = cfg;
  return true;
}

bool validateConfig(const Config& cfg, std::string* error) {
  if (cfg.displayScale <= 0) {
    *error = "--display-scale must be positive";
    return false;
  }
  if (cfg.imuHistoryMs <= 0) {
    *error = "--imu-history-ms must be positive";
    return false;
  }
  if (cfg.depthSyncThresholdUs <= 0) {
    *error = "--depth-sync-threshold-us must be positive";
    return false;
  }
  if (cfg.colorCount < 1 || cfg.colorCount > 8) {
    *error = "--color-count must be in 1..8";
    return false;
  }
  if (cfg.depthMax <= 0) {
    *error = "--depth-max must be positive";
    return false;
  }
  if (cfg.sync == "pts" && cfg.noColor) {
    *error = "--sync pts requires color; remove --no-color";
    return false;
  }
  return true;
}

const char* usageText() {
  return
      "DigiAcq Client: color / stereo-depth / IMU attitude viewer.\n"
      "\n"
      "Keys: q / Esc quit, s save the composed canvas as PNG.\n"
      "\n"
      "Diagnostics (use these first when the window stays black):\n"
      "  --list-devices          list every UVC device and its native formats, then exit\n"
      "  --probe                 open the configured devices and report received samples\n"
      "  --probe-samples N       samples per device for --probe (default 10)\n"
      "  --list-com-ports        list the COM ports that exist right now, then exit\n"
      "  --imu-probe SEC         read the IMU port for SEC seconds and report, then exit\n"
      "  --depth-probe SEC       watch the raw depth stream, per-frame health + verdict\n"
      "  --stream-probe SEC      watch colour + depth + IMU together, one line per second\n"
      "  --pts-probe SEC         print colour and depth timestamps side by side\n"
      "  --imu-axis-probe SEC    correlate the raw gyro against the displayed angles, so a\n"
      "                          'this rotation looks backwards' report can be settled by\n"
      "                          measurement instead of by guessing axis names\n"
      "  --debug                 print per-frame diagnostics to the console\n"
      "\n"
      "Sources:\n"
      "  --no-color / --no-depth / --no-imu    disable a source\n"
      "  --sync off|pts                        PTS pairing (color/depth/IMU)\n"
      "  --color-count N                       cameras tiled in the mosaic\n"
      "  --color-index N                       fallback colour device index\n"
      "  --depth-index N                       fallback depth device index\n"
      "  --no-color-index-auto                 trust --color-index, do not probe\n"
      "  --no-depth-index-auto                 trust --depth-index, do not probe\n"
      "\n"
      "Synchronisation:\n"
      "  --show-deltas                         show the imu-color and depth-color gaps on the\n"
      "                                        status bar (default off; independent of --sync)\n"
      "  --depth-drop N                        depth frames discarded at start (default 3)\n"
      "  --depth-sync-threshold-us F           max colour/depth gap accepted (default 16666)\n"
      "  --match-max-us F                      max colour/IMU gap accepted (default 50000)\n"
      "  --imu-history-ms F                    IMU history kept for matching (default 3000)\n"
      "\n"
      "IMU:\n"
      "  --imu-port COMx                       serial port of the IMU\n"
      "  --imu-device bmi088|scs3302           sensor model (default bmi088)\n"
      "  --ahrs none|mahony|madgwick           attitude filter (default mahony)\n"
      "  --calibration-file PATH               accelerometer bias file\n"
      "  --no-calibration                      ignore the calibration file\n"
      "  --imu-flip-axes x,y,z                 mirror the attitude display (default none)\n"      "  --imu-mount-rot DEG                  rotate the IMU frame about the vertical axis;\n"
      "                                       90 or -90 exchanges the X and Y axes when\n"
      "                                       the sensor is mounted turned (default -90)\n"      "  --imu-invert-axis none|x|y|z          sensor-frame calibration only\n"
      "\n"
      "Rendering:\n"
      "  --depth-max V                         fixed depth heatmap ceiling\n"
      "  --display-scale S                     scale the composed window\n"
      "  --max-frames N                        exit after N UI frames\n"
      "  --keep-mosaic N                       save the Nth colour frame at native size\n"
      "\n"
      "Run --help for this text.  See README.md for the full reference.\n";
}

}  // namespace da
