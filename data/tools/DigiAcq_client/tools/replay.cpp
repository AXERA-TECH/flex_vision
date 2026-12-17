// Offline replay tool: drive the core pipeline from recorded samples.
//
// The rewrite guide's §5.1 method is "turn hardware debugging into a repeatable
// check": record raw samples once, replay them under a virtual clock, and diff
// the rendered PNG against the Python build's.  This tool is the replay half.
//
// Directory layout it expects (all files optional, ASCII names):
//   <dir>/color/NNNNNN.mjpg    colour sample, one file per frame, in order
//   <dir>/depth/NNNNNN.yuy2    depth carrier, one file per frame, in order
//   <dir>/imu/NNNNNN.bin       raw serial bytes, concatenated in order
//   <dir>/times.txt            optional "<name> <arrival_seconds>" per sample;
//                              without it each sample advances one frame period
//
// It prints, per pair produced by the same SyncTracker the viewer uses, the
// colour PTS, the depth PTS and the residual - which is exactly the line the
// guide asks to compare.
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "constants.h"
#include "depth_carrier.h"
#include "imu_packet.h"
#include "jpeg_meta.h"
#include "pts_pairing.h"
#include "quat.h"

namespace fs = std::filesystem;

namespace {

std::vector<uint8_t> readFile(const fs::path& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) return {};
  return std::vector<uint8_t>((std::istreambuf_iterator<char>(input)),
                              std::istreambuf_iterator<char>());
}

std::vector<fs::path> listSamples(const fs::path& dir, const char* extension) {
  std::vector<fs::path> files;
  if (!fs::is_directory(dir)) return files;
  for (const fs::directory_entry& entry : fs::directory_iterator(dir)) {
    if (!entry.is_regular_file()) continue;
    if (entry.path().extension() == extension) files.push_back(entry.path());
  }
  std::sort(files.begin(), files.end());
  return files;
}

void usage() {
  std::printf(
      "usage: digi_replay <sample-dir> [--sync-threshold US] [--depth-max V]\n"
      "\n"
      "  <sample-dir>/color/*.mjpg   colour JPEG frames (AXTS APP15 required)\n"
      "  <sample-dir>/depth/*.yuy2   RVLD depth carriers\n"
      "  <sample-dir>/imu/*.bin      raw IMU serial bytes (optional)\n"
      "\n"
      "Prints one line per colour/depth pair: colour PTS, depth PTS, residual.\n");
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    usage();
    return 2;
  }

  fs::path root = argv[1];
  double thresholdUs = da::kDepthPtsThresholdUs;
  for (int i = 2; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--sync-threshold" && i + 1 < argc) {
      thresholdUs = std::stod(argv[++i]);
    } else if (arg == "--depth-max" && i + 1 < argc) {
      (void)std::stod(argv[++i]);  // accepted for symmetry; not used here
    } else if (arg == "-h" || arg == "--help") {
      usage();
      return 0;
    } else {
      std::fprintf(stderr, "unknown option: %s\n", arg.c_str());
      return 2;
    }
  }

  const std::vector<fs::path> colorFiles = listSamples(root / "color", ".mjpg");
  const std::vector<fs::path> depthFiles = listSamples(root / "depth", ".yuy2");
  const std::vector<fs::path> imuFiles = listSamples(root / "imu", ".bin");
  std::printf("replay: %s\n  colour=%zu depth=%zu imu=%zu threshold=%.0fus\n",
              root.string().c_str(), colorFiles.size(), depthFiles.size(), imuFiles.size(),
              thresholdUs);
  if (colorFiles.empty() || depthFiles.empty()) {
    std::fprintf(stderr, "replay: need at least one colour and one depth sample\n");
    return 1;
  }

  // IMU samples are replayed first so the timestamp domains can be inspected
  // even when the video pairing fails.
  da::PacketParser parser;
  std::vector<da::ImuGroup> groups;
  size_t imuBytes = 0;
  for (const fs::path& path : imuFiles) {
    const std::vector<uint8_t> bytes = readFile(path);
    imuBytes += bytes.size();
    if (!bytes.empty()) parser.feed(bytes.data(), bytes.size(), &groups);
  }
  if (!imuFiles.empty()) {
    std::printf("replay: imu bytes=%zu records=%zu packets=%lld crc_errors=%lld\n", imuBytes,
                groups.size(), parser.packets(), parser.crcErrors());
  }

  da::SyncTracker tracker;
  std::deque<da::ColorItem> colors;
  std::deque<da::DepthItem> depths;

  size_t c = 0;
  size_t d = 0;
  long long pairs = 0;
  long long takes = 0;
  long long badColor = 0;
  long long badDepth = 0;
  long long badDecode = 0;

  // Round-robin: interleave one colour and one depth sample per round, which is
  // what the live viewer sees at 30 fps on both channels.
  while (c < colorFiles.size() || d < depthFiles.size()) {
    if (c < colorFiles.size()) {
      const std::vector<uint8_t> bytes = readFile(colorFiles[c]);
      const std::optional<da::ColorMeta> meta =
          da::parseColorMeta(bytes.data(), bytes.size());
      if (!meta.has_value()) {
        ++badColor;
      } else {
        colors.push_back(da::ColorItem{static_cast<double>(meta->timestampUs),
                                       static_cast<long long>(c), c,
                                       static_cast<double>(meta->stereoPtsUs)});
        while (colors.size() > 8) colors.pop_front();
      }
      ++c;
    }
    if (d < depthFiles.size()) {
      const std::vector<uint8_t> bytes = readFile(depthFiles[d]);
      size_t payloadOffset = 0;
      const std::optional<da::DepthMeta> meta =
          da::parseDepthHeader(bytes.data(), bytes.size(), &payloadOffset);
      if (!meta.has_value() || !meta->hasTimestamp) {
        ++badDepth;
      } else {
        depths.push_back(da::DepthItem{static_cast<double>(meta->timestampUs),
                                       static_cast<long long>(d), d});
        while (depths.size() > 8) depths.pop_front();
      }
      ++d;
    }

    const std::optional<da::PairResult> pair = tracker.take(&colors, &depths, 8, thresholdUs);
    ++takes;
    if (pair.has_value()) {
      ++pairs;
      std::printf("PAIR color_seq=%lld depth_seq=%lld color_pts=%.0f depth_pts=%.0f "
                  "raw=%.0f offset=%.0f\n",
                  pair->color.seq, pair->depth.seq, pair->color.ptsUs, pair->depth.ptsUs,
                  pair->rawDeltaUs, pair->offsetUs);
      // Sanity-check that the paired depth sample still decodes.
      const std::vector<uint8_t> depthBytes = readFile(depthFiles[pair->depth.payload]);
      std::vector<uint16_t> depth;
      if (!da::parseDepthFrame(depthBytes.data(), depthBytes.size(), &depth).has_value()) {
        ++badDecode;
      }
    }
  }

  std::printf(
      "# replay: takes=%lld pairs=%lld bad_colour_meta=%lld bad_depth_meta=%lld "
      "bad_depth_decode=%lld\n",
      takes, pairs, badColor, badDepth, badDecode);
  return 0;
}
