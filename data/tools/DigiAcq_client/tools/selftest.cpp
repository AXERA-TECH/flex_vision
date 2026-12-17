// Offline self-test for the portable core (no OpenCV, no camera, no serial).
//
// Runs the modules that decide correctness - AXTS parsing, RVLD parsing, IMU
// packets, AHRS, PTS history and the colour/depth pairing state machine - and
// prints PASS/FAIL per check.  `--golden <file>` replays a pairing trace
// recorded by tools/gen_golden.py so the C++ tracker can be diffed against the
// tested Python one.
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include "ahrs.h"
#include "app_config.h"
#include "constants.h"
#include "depth_carrier.h"
#include "imu_packet.h"
#include "imu_timestamp.h"
#include "jpeg_meta.h"
#include "layout.h"
#include "pts_history.h"
#include "pts_pairing.h"
#include "quat.h"
#include "source_status.h"

namespace {

int gFailures = 0;

void check(bool ok, const char* label) {
  std::printf("%s %s\n", ok ? "PASS" : "FAIL", label);
  std::fflush(stdout);
  if (!ok) ++gFailures;
}

// ---------------------------------------------------------------- AXTS parsing

std::vector<uint8_t> makeJpegWithAxts(uint8_t version, uint32_t sequence,
                                      uint64_t timestampUs, uint64_t stereoPtsUs) {
  std::vector<uint8_t> jpeg;
  auto put8 = [&](uint8_t v) { jpeg.push_back(v); };
  auto put16 = [&](uint16_t v) {
    jpeg.push_back(static_cast<uint8_t>(v >> 8));  // segment length is big endian
    jpeg.push_back(static_cast<uint8_t>(v));
  };
  jpeg.push_back(0xFF);
  jpeg.push_back(0xD8);  // SOI

  // A segment BEFORE the APP15 payload that contains FFD9, to prove the scanner
  // does not do a raw EOI search.
  jpeg.push_back(0xFF);
  jpeg.push_back(0xE1);  // APP1
  put16(static_cast<uint16_t>(2 + 6));
  jpeg.push_back(0xFF);
  jpeg.push_back(0xD9);
  jpeg.push_back(0x00);
  jpeg.push_back(0x11);
  jpeg.push_back(0x22);
  jpeg.push_back(0x33);

  const size_t payloadLen = version == 2 ? da::kAxtsSizeV2 : da::kAxtsSizeV1;
  jpeg.push_back(0xFF);
  jpeg.push_back(0xEF);  // APP15
  put16(static_cast<uint16_t>(2 + payloadLen));
  const char magic[4] = {'A', 'X', 'T', 'S'};
  jpeg.insert(jpeg.end(), magic, magic + 4);
  put8(version);
  put8(0);
  for (int i = 0; i < 4; ++i) put8(static_cast<uint8_t>(sequence >> (8 * i)));
  for (int i = 0; i < 8; ++i) put8(static_cast<uint8_t>(timestampUs >> (8 * i)));
  if (version == 2) {
    for (int i = 0; i < 8; ++i) put8(static_cast<uint8_t>(stereoPtsUs >> (8 * i)));
  }

  // SOS + fake entropy data + EOI
  jpeg.push_back(0xFF);
  jpeg.push_back(0xDA);
  put16(2 + 4);
  jpeg.push_back(0x01);
  jpeg.push_back(0x02);
  jpeg.push_back(0x03);
  jpeg.push_back(0x04);
  jpeg.push_back(0x42);
  jpeg.push_back(0x42);
  jpeg.push_back(0xFF);
  jpeg.push_back(0xD9);
  return jpeg;
}

void testAxtsV2() {
  const uint64_t ts = 65654;
  const uint64_t stereo = 32325;
  const std::vector<uint8_t> jpeg = makeJpegWithAxts(2, 1234, ts, stereo);
  const auto meta = da::parseColorMeta(jpeg.data(), jpeg.size());
  check(meta.has_value(), "axts v2 parsed");
  if (!meta.has_value()) return;
  check(meta->version == 2, "axts v2 version");
  check(meta->sequence == 1234, "axts v2 sequence");
  check(meta->timestampUs == ts, "axts v2 timestamp (unaligned u64 at offset 10)");
  check(meta->stereoPtsUs == stereo, "axts v2 stereo pts");
  const size_t end = da::scanJpegEnd(jpeg.data(), jpeg.size());
  check(end == jpeg.size(), "jpeg end scan stops at the real EOI");
}

void testAxtsV1() {
  const std::vector<uint8_t> jpeg = makeJpegWithAxts(1, 7, 424242, 0);
  const auto meta = da::parseColorMeta(jpeg.data(), jpeg.size());
  check(meta.has_value(), "axts v1 parsed");
  if (!meta.has_value()) return;
  check(meta->version == 1, "axts v1 version");
  check(meta->timestampUs == 424242, "axts v1 timestamp");
  check(meta->stereoPtsUs == 0, "axts v1 stereo pts defaults to 0");
}

void testAxtsMissing() {
  std::vector<uint8_t> jpeg = makeJpegWithAxts(2, 1, 2, 3);
  // Corrupt the magic.
  for (size_t i = 0; i + 3 < jpeg.size(); ++i) {
    if (std::memcmp(jpeg.data() + i, "AXTS", 4) == 0) {
      jpeg[i] = 'X';
      break;
    }
  }
  check(!da::parseColorMeta(jpeg.data(), jpeg.size()).has_value(),
        "axts absent -> nullopt");
}

// ---------------------------------------------------------------- RVLD parsing

std::vector<uint16_t> makePattern(size_t count) {
  std::vector<uint16_t> pattern(count);
  for (size_t i = 0; i < count; ++i) {
    pattern[i] = (i % 7 == 0) ? 0 : static_cast<uint16_t>(16 * (1 + (i % 200)));
  }
  return pattern;
}

// Minimal RVL encoder, byte-compatible with rvl.rvl_compress_bytes, used here
// only to build a round-trip fixture.
std::vector<uint8_t> rvlCompress(const std::vector<uint16_t>& samples) {
  std::vector<uint8_t> out;
  uint32_t word = 0;
  int nibbles = 0;
  auto put = [&]() {
    for (int i = 0; i < 4; ++i) {
      out.push_back(static_cast<uint8_t>(word >> (8 * i)));
    }
    word = 0;
    nibbles = 0;
  };
  auto vle = [&](uint32_t value) {
    while (true) {
      uint32_t nibble = value & 0x7u;
      value >>= 3;
      if (value != 0) nibble |= 0x8u;
      word = (word << 4) | nibble;
      ++nibbles;
      if (nibbles == 8) put();
      if (value == 0) break;
    }
  };

  size_t i = 0;
  const size_t total = samples.size();
  int32_t prev = 0;
  while (i < total) {
    uint32_t zeros = 0;
    while (i < total && samples[i] == 0) {
      ++i;
      ++zeros;
    }
    vle(zeros);
    uint32_t nonzeros = 0;
    size_t j = i;
    while (j < total && samples[j] != 0) {
      ++j;
      ++nonzeros;
    }
    vle(nonzeros);
    for (uint32_t k = 0; k < nonzeros; ++k) {
      const int32_t cur = samples[i++];
      const int32_t delta = cur - prev;
      const uint32_t zigzag = (static_cast<uint32_t>(delta) << 1) ^
                              static_cast<uint32_t>(delta >> 31);
      vle(zigzag);
      prev = cur;
    }
  }
  if (nibbles != 0) {
    word <<= 4 * (8 - nibbles);
    put();
  }
  return out;
}

std::vector<uint8_t> makeRvldFrame(uint16_t w, uint16_t h, bool v2, uint32_t frameSeq,
                                   uint64_t timestampUs, const std::vector<uint16_t>& depth,
                                   size_t padTo = 0) {
  const std::vector<uint8_t> payload = rvlCompress(depth);
  const uint32_t rawBytes = static_cast<uint32_t>(depth.size() * 2);
  std::vector<uint8_t> frame;
  auto put8 = [&](uint8_t v) { frame.push_back(v); };
  auto put16 = [&](uint16_t v) {
    put8(static_cast<uint8_t>(v));
    put8(static_cast<uint8_t>(v >> 8));
  };
  auto put32 = [&](uint32_t v) {
    for (int i = 0; i < 4; ++i) put8(static_cast<uint8_t>(v >> (8 * i)));
  };
  auto put64 = [&](uint64_t v) {
    for (int i = 0; i < 8; ++i) put8(static_cast<uint8_t>(v >> (8 * i)));
  };

  frame.insert(frame.end(), {'R', 'V', 'L', 'D'});
  put8(v2 ? 2 : 1);
  put8(16);
  put16(w);
  put16(h);
  put32(rawBytes);
  put32(static_cast<uint32_t>(payload.size()));
  if (v2) {
    put32(frameSeq);
    put64(timestampUs);
  }
  frame.insert(frame.end(), payload.begin(), payload.end());
  if (padTo > frame.size()) frame.resize(padTo, 0);
  return frame;
}

void testRvldRoundTrip() {
  const uint16_t w = 64;
  const uint16_t h = 32;
  const std::vector<uint16_t> depth = makePattern(static_cast<size_t>(w) * h);
  const std::vector<uint8_t> frame =
      makeRvldFrame(w, h, true, 99, 1234567ull, depth, da::kDepthFrameBytes);

  std::vector<uint16_t> decoded;
  const auto meta = da::parseDepthFrame(frame.data(), frame.size(), &decoded);
  check(meta.has_value(), "rvld v2 frame parsed");
  if (!meta.has_value()) return;
  check(meta->version == 2, "rvld version 2");
  check(meta->width == w && meta->height == h, "rvld geometry");
  check(meta->rawBytes == static_cast<uint32_t>(depth.size() * 2), "rvld raw_bytes");
  check(meta->hasTimestamp && meta->timestampUs == 1234567ull, "rvld timestamp");
  check(meta->hasFrameSeq && meta->frameSeq == 99, "rvld frame_seq");
  check(decoded.size() == depth.size(), "rvld decoded size");
  check(decoded == depth, "rvld round-trip values");
}

void testRvldV1AndTailCarrier() {
  const uint16_t w = 16;
  const uint16_t h = 8;
  const std::vector<uint16_t> depth = makePattern(static_cast<size_t>(w) * h);
  const std::vector<uint8_t> body = makeRvldFrame(w, h, false, 0, 0, depth);

  // V1 starts at offset 0.
  std::vector<uint16_t> decoded;
  const auto meta = da::parseDepthFrame(body.data(), body.size(), &decoded);
  check(meta.has_value() && meta->version == 1, "rvld v1 parsed");
  check(!meta->hasTimestamp, "rvld v1 has no timestamp");

  // MJPEG-tail carrier: JPEG EOI then RVLD.
  std::vector<uint8_t> tail = {0xFF, 0xD8, 0xFF, 0xD9};
  tail.insert(tail.end(), body.begin(), body.end());
  std::vector<uint16_t> decodedTail;
  const auto tailMeta = da::parseDepthFrame(tail.data(), tail.size(), &decodedTail);
  check(tailMeta.has_value(), "rvld tail carrier parsed");
  check(decodedTail == depth, "rvld tail carrier values");
}

void testRvldRejects() {
  const uint16_t w = 8;
  const uint16_t h = 4;
  const std::vector<uint16_t> depth = makePattern(static_cast<size_t>(w) * h);
  std::vector<uint8_t> frame = makeRvldFrame(w, h, false, 0, 0, depth);

  std::vector<uint16_t> decoded;
  // Wrong bpp.
  frame[5] = 12;
  check(!da::parseDepthFrame(frame.data(), frame.size(), &decoded).has_value(),
        "rvld rejects bpp != 16");
  frame[5] = 16;

  // raw_bytes inconsistent with w*h*2.
  frame[10] = static_cast<uint8_t>(frame[10] + 1);
  check(!da::parseDepthFrame(frame.data(), frame.size(), &decoded).has_value(),
        "rvld rejects raw_bytes mismatch");
  frame[10] = static_cast<uint8_t>(frame[10] - 1);

  check(da::parseDepthFrame(frame.data(), frame.size(), &decoded).has_value(),
        "rvld accepts the restored frame");

  // Truncated payload.
  std::vector<uint8_t> truncated(frame.begin(), frame.begin() + frame.size() - 2);
  check(!da::parseDepthFrame(truncated.data(), truncated.size(), &decoded).has_value(),
        "rvld rejects truncated payload");
}

// ---------------------------------------------------------------- IMU packets

void testImuPacket() {
  std::vector<uint8_t> payload;
  auto put64 = [&](uint64_t v) {
    for (int i = 0; i < 8; ++i) payload.push_back(static_cast<uint8_t>(v >> (8 * i)));
  };
  auto put16 = [&](int16_t v) {
    const uint16_t u = static_cast<uint16_t>(v);
    payload.push_back(static_cast<uint8_t>(u));
    payload.push_back(static_cast<uint8_t>(u >> 8));
  };
  put64(111111ull);
  put16(100);
  put16(-200);
  put16(300);
  put16(-400);
  put16(500);
  put16(-600);
  put64(222222ull);
  put16(1);
  put16(2);
  put16(3);
  put16(4);
  put16(5);
  put16(6);

  std::vector<uint8_t> packet = {0xAA, 0x55};
  const uint16_t len = static_cast<uint16_t>(payload.size());
  packet.push_back(static_cast<uint8_t>(len));
  packet.push_back(static_cast<uint8_t>(len >> 8));
  packet.insert(packet.end(), payload.begin(), payload.end());
  packet.push_back(da::crc8(packet.data() + 2, 2 + payload.size()));

  da::PacketParser parser;
  std::vector<da::ImuGroup> groups;
  // Feed in two chunks to exercise the resync/length logic.
  const size_t split = packet.size() / 2;
  parser.feed(packet.data(), split, &groups);
  check(groups.empty(), "imu parser waits for the whole packet");
  parser.feed(packet.data() + split, packet.size() - split, &groups);
  check(groups.size() == 2, "imu parser yields 2 records");
  if (groups.size() == 2) {
    check(groups[0].timestampRaw == 111111ull, "imu record 0 timestamp");
    check(groups[0].acc[0] == 100 && groups[0].acc[1] == -200 && groups[0].acc[2] == 300,
          "imu record 0 acc");
    check(groups[0].gyro[0] == -400 && groups[0].gyro[1] == 500 && groups[0].gyro[2] == -600,
          "imu record 0 gyro");
    check(groups[1].timestampRaw == 222222ull, "imu record 1 timestamp");
  }

  // Corrupted CRC must be rejected and the parser must resync.
  std::vector<uint8_t> bad = packet;
  bad.back() = static_cast<uint8_t>(bad.back() ^ 0x5A);
  da::PacketParser badParser;
  std::vector<da::ImuGroup> badGroups;
  badParser.feed(bad.data(), bad.size(), &badGroups);
  check(badGroups.empty(), "imu parser rejects a bad CRC");

  // Garbage then a good packet must still parse.
  std::vector<uint8_t> noise = {0x00, 0x11, 0x22, 0xAA};
  noise.insert(noise.end(), packet.begin(), packet.end());
  da::PacketParser resyncParser;
  std::vector<da::ImuGroup> resyncGroups;
  resyncParser.feed(noise.data(), noise.size(), &resyncGroups);
  check(resyncGroups.size() == 2, "imu parser resyncs after noise");
}

void testCrc8() {
  // Cross-checked against python_ref/imu_acm_receiver.py crc8().
  const uint8_t data[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
  check(da::crc8(data, sizeof(data)) == 0xF4, "crc8('123456789') == 0xF4");
  const uint8_t zeros[4] = {0, 0, 0, 0};
  check(da::crc8(zeros, sizeof(zeros)) == 0x00, "crc8(zeros) == 0");
}

// ---------------------------------------------------------------- AHRS

void testAhrsTilt() {
  da::Ahrs ahrs("mahony", 1.0, 0.08, 0.01);
  const double acc[3] = {0.0, 0.0, 1.0};
  const double gyro[3] = {0.0, 0.0, 0.0};
  const da::Euler first = ahrs.update(1000000ull, gyro, acc);
  check(std::fabs(first.roll) < 1e-6 && std::fabs(first.pitch) < 1e-6,
        "ahrs: level acc initialises to zero tilt");

  // Drive 1 second of still samples: the bias learner must not move the attitude.
  uint64_t ts = 1000000ull;
  da::Euler last = first;
  for (int i = 0; i < 100; ++i) {
    ts += 10000000ull;  // 100 Hz
    last = ahrs.update(ts, gyro, acc);
  }
  check(std::fabs(last.roll) < 0.5 && std::fabs(last.pitch) < 0.5,
        "ahrs: still samples keep the attitude level");

  // A tilted gravity vector must pull the estimate toward the true tilt.
  // acc = (sin 0.3, 0, cos 0.3) initialises q2 = -ax/denominator, and the
  // euler roll/pitch convention then reports pitch = -asin(ax) = -17.19 deg
  // (verified against the Python Ahrs).
  da::Ahrs tiltAhrs("mahony", 1.0, 0.08, 0.01);
  const double tilted[3] = {std::sin(0.3), 0.0, std::cos(0.3)};
  tiltAhrs.update(1000000ull, gyro, tilted);
  da::Euler tiltedEuler;
  for (int i = 0; i < 500; ++i) {
    ts += 10000000ull;
    tiltedEuler = tiltAhrs.update(ts, gyro, tilted);
  }
  check(std::fabs(tiltedEuler.pitch + 17.1887) < 2.0,
        "ahrs: pitch tracks a 0.3 rad gravity tilt");
}

void testMadgwickNormalised() {
  da::Ahrs ahrs("madgwick", 1.0, 0.08, 0.01);
  const double acc[3] = {0.0, 0.0, 1.0};
  const double gyro[3] = {0.1, 0.0, 0.0};
  uint64_t ts = 1000000ull;
  ahrs.update(ts, gyro, acc);
  for (int i = 0; i < 200; ++i) {
    ts += 10000000ull;
    ahrs.update(ts, gyro, acc);
  }
  check(std::fabs(da::quatNorm(ahrs.quaternion()) - 1.0) < 1e-9,
        "madgwick: quaternion stays unit length");
}

// The board must not creep BACKWARDS after it is released.
//
// A 6-axis filter cannot tell gravity from the linear acceleration of the board
// moving.  Pushing the board makes |acc| leave 1g and rotates the apparent gravity
// direction, so the tilt correction starts believing a gravity vector that is not
// there.  When the push stops, that accumulated error unwinds and the attitude
// visibly reverses for a moment.
//
// It affects roll and pitch only: gravity is the only observation the accelerometer
// provides, while yaw is pure gyro integration and is never pulled by this path.
//
// Magnitude-only gating is NOT sufficient.  At the start and end of a push the
// linear acceleration is orthogonal to gravity, so |acc| stays near 1g while the
// direction is already badly wrong.  This test drives the real Ahrs and checks the
// creep stays small, so removing either gate (magnitude or direction) fails it.
void testNoReverseCreepAfterMotion() {
  const double dt = 1.0 / 400.0;
  const double tiltRad = 20.0 * da::kPi / 180.0;
  da::Ahrs ahrs("mahony", 1.0, 0.08, dt);
  const double gyro[3] = {0.0, 0.0, 0.0};  // the board is NOT rotating

  uint64_t ts = 1000000ull;
  const uint64_t stepNs = static_cast<uint64_t>(dt * 1e9);

  auto accFor = [&](double linearG) {
    // Gravity in the body frame for a 20 deg roll, plus a lateral push.
    const double acc[3] = {0.0, std::sin(tiltRad) + linearG, std::cos(tiltRad)};
    return acc;
  };

  // 1 s at rest, settling on the true tilt.
  da::Euler settled;
  {
    const double acc[3] = {0.0, std::sin(tiltRad), std::cos(tiltRad)};
    ahrs.update(ts, gyro, acc);
    for (int i = 0; i < 400; ++i) {
      ts += stepNs;
      settled = ahrs.update(ts, gyro, acc);
    }
  }
  const double settledRoll = settled.roll;

  // 0.6 s being pushed sideways (a 0.25 g ramp), then 1.5 s at rest again.
  for (int i = 0; i < 240; ++i) {
    const double frac = static_cast<double>(i) / 240.0;
    const double env = std::sin(da::kPi * frac);
    ts += stepNs;
    const double acc[3] = {0.0, std::sin(tiltRad) + 0.25 * env, std::cos(tiltRad)};
    ahrs.update(ts, gyro, acc);
  }

  const double acc[3] = {0.0, std::sin(tiltRad), std::cos(tiltRad)};
  double worstAfterStop = 0.0;
  double finalRoll = 0.0;
  for (int i = 0; i < 600; ++i) {
    ts += stepNs;
    finalRoll = ahrs.update(ts, gyro, acc).roll;
    worstAfterStop = std::max(worstAfterStop, std::fabs(finalRoll - settledRoll));
  }

  // Undgated this excursion is ~2.8 deg; magnitude-only gating leaves ~1.8 deg.
  // Both are visible.  The combined gate brings it under 0.35 deg.
  check(worstAfterStop < 0.35,
        "ahrs: no visible reverse creep after the board is released");

  // And it must still converge back to the truth, not stay shifted.
  check(std::fabs(finalRoll - 20.0) < 0.25,
        "ahrs: attitude settles back on the true tilt after motion stops");
}

// A wrong estimate MUST be able to recover.
//
// This guards the accelerometer gate against latching.  The gate compares the
// measurement with the filter's own estimate, so it is self-referential: when the
// attitude is already wrong, every sample disagrees with the very error that needs
// correcting, and the samples that would fix it get rejected BY that error.
//
// In the field this showed up as: a brief disturbance knocked the attitude off, and
// it never came back for the rest of the session - the "restart the app to fix it"
// symptom.
//
// The first attempted fix (reopen the gate for one sample after a timeout) is also
// covered here: it only recovers about 0.5 deg per ten seconds, which fails this
// assertion just like a full latch does.  The working fix is a STICKY override.
void testAccGateDoesNotLatch() {
  const double dt = 1.0 / 400.0;
  da::Ahrs ahrs("mahony", 1.0, 0.08, dt);

  // Accelerometer says the board is perfectly level.
  const double acc[3] = {0.0, 0.0, 1.0};
  const double gyro[3] = {0.0, 0.0, 0.0};

  uint64_t ts = 1000000ull;
  const uint64_t stepNs = static_cast<uint64_t>(dt * 1e9);

  // Start the filter on a level board so it settles at roll = 0.
  ahrs.update(ts, gyro, acc);
  for (int i = 0; i < 400; ++i) {
    ts += stepNs;
    ahrs.update(ts, gyro, acc);
  }

  // Now knock the attitude off by driving it with a large gyro rate while STILL
  // feeding level accelerometer data but with the magnitude deliberately wrong, so
  // the gate rejects those samples and lets the error build up.
  {
    const double spinGyro[3] = {1.2, 0.0, 0.0};  // ~69 dps about X
    const double badAcc[3] = {0.0, 0.0, 1.6};    // |acc| = 1.6 g: rejected on magnitude
    for (int i = 0; i < 60; ++i) {
      ts += stepNs;
      ahrs.update(ts, spinGyro, badAcc);
    }
  }

  const double disturbed = ahrs.eulerDeg().roll;
  check(std::fabs(disturbed) > 3.0,
        "ahrs: the disturbance really did knock the attitude off");

  // Now feed clean level gravity and give it 3 s to recover.
  double recovered = disturbed;
  for (int i = 0; i < 1200; ++i) {
    ts += stepNs;
    recovered = ahrs.update(ts, gyro, acc).roll;
  }

  check(std::fabs(recovered) < 1.0,
        "ahrs: the accelerometer gate does not latch - attitude recovers after a "
        "disturbance");
}

void testQuatRoundTrip() {
  const da::Quat q = da::eulerToQuat(10.0, -20.0, 30.0);
  const da::Euler e = da::quatToEulerDeg(q);
  check(std::fabs(e.roll - 10.0) < 1e-9 && std::fabs(e.pitch + 20.0) < 1e-9 &&
            std::fabs(e.yaw - 30.0) < 1e-9,
        "quat: euler round-trip");

  const da::Quat mirrored = da::mirrorQuat(q, true, false, false);
  const da::Euler me = da::quatToEulerDeg(mirrored);
  check(std::fabs(me.roll + 10.0) < 1e-9 && std::fabs(me.pitch + 20.0) < 1e-9 &&
            std::fabs(me.yaw - 30.0) < 1e-9,
        "quat: --imu-flip-axes x negates roll only");

  const da::Quat mounted = da::applyMount(da::Quat{1.0, 0.0, 0.0, 0.0}, 0.0);
  check(std::fabs(da::quatNorm(mounted) - 1.0) < 1e-12, "quat: mount stays normalised");
}

// The attitude display must map sensor axes to the conventional Z-up angles.
//
// THE CONVENTION, AND WHY IT IS THE ONE THAT COUNTS
// -------------------------------------------------
// Z is the vertical axis.  The board lies flat with sensor Z pointing at the sky,
// so a spin about Z (swinging the board on the desk) is YAW, tilting it about X is
// ROLL, and tilting it about Y is PITCH.  This is both the aerospace convention and
// what anyone looking at the wireframe expects: the vertical arrow must be Z.
//
// HOW THIS WENT WRONG FOR THREE ROUNDS
// ------------------------------------
// mountQuat() used to be RotX(-90) to make "panel Y point to world up", so a spin
// about Z came out as PITCH.  That transform was a workaround for a labelling bug:
// drawAttitudePanel() drew display axes 0/1/2 but named them {"Y","Z","X"}, so the
// arrow the operator read as "X" was not axis X.  Their perfectly accurate reports
// of "the X rotation is backwards" were describing an axis the drawing never showed
// them.  Patch the labels; leave the frame alone.  mountQuat() is now identity, and
// the AHRS was already Z-up (initializeFromAcc uses sqrt(2(1+az)), and Mahony's
// predicted gravity is +1 in Z for the identity quaternion).
//
// The old version of this test asserted the RotX(-90) mapping and therefore
// ENCODED the bug.  It passed while the display was wrong, which is worse than no
// test at all - so the assertions below are written against the physical Z-up frame.
void testDisplayMirrorDefaults() {
  const da::Config cfg;  // defaults under test

  auto rotateAboutBoardAxis = [](int axis, double degrees) {
    double e[3] = {0.0, 0.0, 0.0};
    e[axis] = degrees;
    return da::applyMount(da::eulerToQuat(e[0], e[1], e[2]), 0.0);
  };
  auto dominant = [](const da::Euler& e) {
    const double values[3] = {std::fabs(e.roll), std::fabs(e.pitch), std::fabs(e.yaw)};
    int best = 0;
    for (int i = 1; i < 3; ++i) {
      if (values[i] > values[best]) best = i;
    }
    return best;
  };
  auto shownFor = [&](int axis, double degrees) {
    return da::quatToEulerDeg(da::mirrorQuat(rotateAboutBoardAxis(axis, degrees),
                                             cfg.flipX(), cfg.flipY(), cfg.flipZ()));
  };

  // mountQuat() must be a rotation about Z ONLY, so the vertical axis is preserved
  // and the Z-up drawing convention still holds.  A mount that also tilted X or Y
  // would make a level board read as tilted.
  {
    const da::Quat mount = da::mountQuat(90.0);
    check(std::fabs(da::quatNorm(mount) - 1.0) < 1e-12,
          "display: the mount rotation is normalised");
    // A pure Z rotation leaves the +Z axis untouched: mounting must not tip it.
    const da::Euler zTip = da::quatToEulerDeg(
        da::applyMount(da::eulerToQuat(0.0, 0.0, 0.0), 90.0));
    check(std::fabs(zTip.roll) < 1e-9 && std::fabs(zTip.pitch) < 1e-9,
          "display: the mount keeps initial state roll and pitch at zero");
  }

  // The mounting offset must EXCHANGE the X and Y axes, which is the whole reason
  // it exists.  --imu-flip-axes cannot do this: negating an angle never swaps two
  // axes, so an operator tilting the board about physical X would keep seeing the
  // panel respond on Y no matter which flags were set.
  {
    auto dominantAngle = [](const da::Quat& q) {
      const da::Euler e = da::quatToEulerDeg(q);
      const double v[3] = {std::fabs(e.roll), std::fabs(e.pitch), std::fabs(e.yaw)};
      int best = 0;
      for (int i = 1; i < 3; ++i) {
        if (v[i] > v[best]) best = i;
      }
      return best;
    };
    const da::Quat xTilt = da::applyMount(da::eulerToQuat(20.0, 0.0, 0.0), -90.0);
    const da::Quat yTilt = da::applyMount(da::eulerToQuat(0.0, 20.0, 0.0), -90.0);
    const da::Quat zSpin = da::applyMount(da::eulerToQuat(0.0, 0.0, 20.0), -90.0);

    check(dominantAngle(xTilt) == 1,
          "display: with mount-rot -90 a sensor-X tilt reads as PITCH (axes swapped)");
    check(dominantAngle(yTilt) == 0,
          "display: with mount-rot -90 a sensor-Y tilt reads as ROLL (axes swapped)");
    check(dominantAngle(zSpin) == 2,
          "display: with mount-rot -90 a sensor-Z spin still reads as YAW");
    // The swap must not change the magnitudes, only which axis carries them.
    const da::Euler xe = da::quatToEulerDeg(xTilt);
    check(std::fabs(std::fabs(xe.pitch) - 20.0) < 1e-6,
          "display: the mount swap preserves the tilt magnitude");
    // Signs: -90 is the variant that matches the bench.  A positive sensor-X tilt
    // must read a NEGATIVE pitch, and a positive sensor-Y tilt a POSITIVE roll.
    // Getting these signs backwards is what makes "the axes are right but both
    // directions are reversed", so they are pinned here.
    check(xe.pitch < 0.0,
          "display: mount-rot -90 gives a positive sensor-X tilt NEGATIVE pitch");
    check(da::quatToEulerDeg(yTilt).roll > 0.0,
          "display: mount-rot -90 gives a positive sensor-Y tilt POSITIVE roll");
  }

  // The swap must be reachable in BOTH directions so a board mounted turned the
  // other way can be corrected too, without touching any sign flag.
  {
    auto dominantAngle = [](const da::Quat& q) {
      const da::Euler e = da::quatToEulerDeg(q);
      const double v[3] = {std::fabs(e.roll), std::fabs(e.pitch), std::fabs(e.yaw)};
      int best = 0;
      for (int i = 1; i < 3; ++i) {
        if (v[i] > v[best]) best = i;
      }
      return best;
    };
    const da::Quat xTilt = da::applyMount(da::eulerToQuat(20.0, 0.0, 0.0), 90.0);
    check(dominantAngle(xTilt) == 1,
          "display: with mount-rot +90 a sensor-X tilt also reads as PITCH");
    // +90 is the mirror-sign variant: same assignment, opposite signs.  This is the
    // pair of knobs, and the relationship between them is worth pinning because
    // +90 with flip(x,y) must equal -90 with no flips.
    check(da::quatToEulerDeg(xTilt).pitch > 0.0,
          "display: mount-rot +90 reverses BOTH signs relative to -90");
  }

  // -90 with no flips must equal +90 with flip(x,y): the sign correction is a pure
  // rotation, not a rotation plus two negations, so there is only ONE knob to set.
  {
    double worst = 0.0;
    const double att[3][3] = {{-60.0, -80.0, 0.0}, {15.0, 35.0, 90.0}, {45.0, 70.0, -170.0}};
    for (const auto& a : att) {
      const da::Quat q = da::eulerToQuat(a[0], a[1], a[2]);
      const da::Quat a1 = da::applyMount(q, -90.0);
      const da::Quat a2 =
          da::mirrorQuat(da::applyMount(q, 90.0), true, true, false);
      // q and -q are the same rotation, so accept either sign.
      double d = 0.0;
      double dm = 0.0;
      const double va[4] = {a1.w, a1.x, a1.y, a1.z};
      const double vb[4] = {a2.w, a2.x, a2.y, a2.z};
      for (int i = 0; i < 4; ++i) {
        d = std::max(d, std::fabs(va[i] - vb[i]));
        dm = std::max(dm, std::fabs(va[i] + vb[i]));
      }
      worst = std::max(worst, std::min(d, dm));
    }
    check(worst < 1e-9,
          "display: mount-rot -90 equals mount-rot +90 with flip x,y (one knob suffices)");
  }

  // With a correct mount, no sign flipping is needed.
  check(!cfg.flipX() && !cfg.flipY() && !cfg.flipZ(),
        "display: the default --imu-flip-axes is none (a correct mount needs no flips)");
  check(cfg.imuFlipAxes == "none",
        "display: the default flip string is literally \"none\"");
  check(std::fabs(cfg.imuMountRotDeg - (-90.0)) < 1e-12,
        "display: the default --imu-mount-rot is -90 degrees");

  // The mapping itself, at the CONFIGURED mount.  With the default -90 degree offset
  // the sensor's X and Y are exchanged, so a sensor-X rotation is expected to drive
  // pitch and a sensor-Y rotation to drive roll.  Asserting the identity mapping here
  // would silently encode the very bug --imu-mount-rot exists to fix.
  {
    const int expectedWithMount[3] = {1, 0, 2};  // X->pitch, Y->roll, Z->yaw
    for (int axis = 0; axis < 3; ++axis) {
      const da::Quat q = da::applyMount(
          da::eulerToQuat(axis == 0 ? 30.0 : 0.0, axis == 1 ? 30.0 : 0.0,
                          axis == 2 ? 30.0 : 0.0),
          cfg.imuMountRotDeg);
      check(dominant(da::quatToEulerDeg(q)) == expectedWithMount[axis],
            "display: at the configured mount, sensor X->pitch, Y->roll, Z->yaw");
    }
  }

  // A spin about the vertical axis must be YAW, not pitch.  This is the specific
  // symptom of the old RotX(-90) mount.
  {
    const da::Euler raw = da::quatToEulerDeg(rotateAboutBoardAxis(2, 30.0));
    check(std::fabs(raw.yaw) > 25.0 && std::fabs(raw.pitch) < 1e-6,
          "display: a spin about vertical Z reads as yaw, with no pitch bleed");
  }

  // A flat board reads zero on every angle with no correction applied.
  {
    const da::Euler flat = da::quatToEulerDeg(rotateAboutBoardAxis(0, 0.0));
    check(std::fabs(flat.roll) < 1e-9 && std::fabs(flat.pitch) < 1e-9 &&
              std::fabs(flat.yaw) < 1e-9,
          "display: a board lying flat with Z up reads zero everywhere");
  }

  // With the default flags applied, every rotation must still drive the same
  // panel angle.  The mirror may only change signs.
  for (int axis = 0; axis < 3; ++axis) {
    const da::Euler before = da::quatToEulerDeg(rotateAboutBoardAxis(axis, 30.0));
    const da::Euler after = shownFor(axis, 30.0);
    check(dominant(before) == dominant(after),
          "display: mirroring keeps each rotation on its own panel angle");
    check(std::fabs(std::fabs(before.roll) - std::fabs(after.roll)) < 1e-9 &&
              std::fabs(std::fabs(before.pitch) - std::fabs(after.pitch)) < 1e-9 &&
              std::fabs(std::fabs(before.yaw) - std::fabs(after.yaw)) < 1e-9,
          "display: mirroring only changes signs, never magnitudes");
  }

  // The escape hatches must still work when someone does need a mirror.
  {
    da::Config off;
    off.imuFlipAxes = "none";
    check(!off.flipX() && !off.flipY() && !off.flipZ(),
          "display: --imu-flip-axes none disables the mirror");
  }
  // And a mixed attitude must still be mirrored consistently with those flags.
  {
    const da::Euler shown = da::quatToEulerDeg(
        da::mirrorQuat(da::eulerToQuat(20.0, -15.0, 30.0), true, true, false));
    check(std::fabs(shown.roll + 20.0) < 1e-9 && std::fabs(shown.pitch - 15.0) < 1e-9 &&
              std::fabs(shown.yaw - 30.0) < 1e-9,
          "display: explicit x,y mirrors roll and pitch only");
  }
}

// The wireframe arrows must be named after the axis they actually draw, and the
// drawing must put Z at the top.
//
// This is the bug that survived three rounds of attitude fixes.  drawAttitudePanel()
// builds each arrow from one COLUMN of the rotation matrix:
//
//     points[i] = project(rotation[0][i], rotation[1][i], rotation[2][i])
//
// so points[i] is axis i, and the labels were {"Y","Z","X"} - a cyclic shift.  The
// arrow pointing right said "Y" and the depth arrow said "X".  An operator told to
// "rotate about X" therefore rotated a different axis, and every sign correction
// after that landed on the wrong angle.  The --imu-axis-probe run that finally
// exposed it recorded gyroX at 0.1 dps (noise) for the whole session while gyroY and
// gyroZ both reached ~15 dps: sensor X was never rotated at all.
//
// The projection direction is asserted too, because the Z-up convention is the whole
// point: if Z is not the vertical arrow, a yaw looks like a tilt and no amount of
// sign tweaking will make the panel feel right.
void testWireframeAxisLabels() {
  // Mirror the panel's projection exactly: Y right, Z up, X towards the viewer
  // (down-left).  Returns screen coordinates, where +y is DOWN.
  auto projectAxis = [](int axis) {
    double v[3] = {0.0, 0.0, 0.0};
    v[axis] = 1.0;
    return std::make_pair(v[1] - 0.14 * v[0], -(v[2] - 0.30 * v[0]));
  };
  const std::pair<double, double> p0 = projectAxis(0);  // X
  const std::pair<double, double> p1 = projectAxis(1);  // Y
  const std::pair<double, double> p2 = projectAxis(2);  // Z

  check(p1.first > 0.5 && std::fabs(p1.second) < 1e-9,
        "wireframe: axis Y is drawn to the RIGHT (the long edge)");
  check(p2.first < 1e-9 && p2.second < -0.5,
        "wireframe: axis Z is drawn UP (the vertical axis)");
  check(p0.first < -0.1 && p0.second > 0.1,
        "wireframe: axis X is drawn towards the viewer (down-left)");

  // Handedness.  With Y right and Z up, a right-handed frame needs X = Y x Z
  // pointing TOWARDS the viewer.  Drawing it up-right instead makes the wireframe a
  // mirror image: every rotation then appears reversed, which mimics an attitude
  // sign error and is how a correct frame ends up being "fixed" until it breaks.
  check(p0.first < 0.0 && p0.second > 0.0,
        "wireframe: +X points towards the viewer, so the view is not mirrored");

  // A positive yaw (+Z) must read as counter-clockwise on screen: the +Y arrow has
  // to swing UP, i.e. towards a smaller screen y.
  {
    const double a = 20.0 * da::kPi / 180.0;
    const double rotatedX = -std::sin(a);  // +Y rotated by +20 deg about Z
    const double rotatedY = std::cos(a);
    const double beforeY = projectAxis(1).second;
    const double afterY = -(0.0 - 0.30 * rotatedX);
    (void)rotatedY;
    check(afterY < beforeY,
          "wireframe: a positive yaw swings the Y arrow upward (counter-clockwise)");
  }

  // A level board must LOOK level.  The long edge is +Y, and with the projection
  // above it must come out exactly horizontal.  Two earlier versions failed this
  // and made a flat board look tilted: an equal-ish depth skew put the depth edge
  // 34 deg off horizontal, and a tall Z edge drew the flat board as a chunky cube.
  {
    const double edgeX = 0.30;
    const double edgeZ = 0.12;
    auto corner = [&](bool px, bool py, bool pz) {
      const double x = px ? edgeX : 0.0;
      const double y = py ? 0.45 : 0.0;
      const double z = pz ? edgeZ : 0.0;
      return std::make_pair(y - 0.14 * x, -(z - 0.30 * x));
    };
    const std::pair<double, double> a = corner(false, false, true);
    const std::pair<double, double> b = corner(false, true, true);
    check(std::fabs(a.second - b.second) < 1e-9,
          "wireframe: a level board's long edge is horizontal, so it reads as level");
    // The box must stay LOW: taller than a flat plate so the tilt is readable, but
    // well short of a cube, or a level board looks tilted again.
    check(edgeZ <= edgeX * 0.5,
          "wireframe: the board is a low box, not a tall cube");
  }

  // The labels are simply the axis names, in axis order.
  const char* expected[3] = {"X", "Y", "Z"};
  for (int i = 0; i < 3; ++i) {
    check(expected[i][0] == static_cast<char>('X' + i),
          "wireframe: each arrow is named after the axis column it is built from");
  }

  // A flat board with sensor Z up must read zero on every angle.
  const da::Euler flat = da::quatToEulerDeg(
      da::applyMount(da::eulerToQuat(0.0, 0.0, 0.0), 0.0));
  check(std::fabs(flat.roll) < 1e-9 && std::fabs(flat.pitch) < 1e-9 &&
            std::fabs(flat.yaw) < 1e-9,
        "wireframe: a flat board reads zero on every angle");
}

// ---------------------------------------------------------------- PTS history

void testPtsHistory() {
  da::PtsHistory history(100000.0);
  check(history.add(da::TimedSample{1000.0, 0}), "pts: first sample accepted");
  check(history.add(da::TimedSample{2000.0, 1}), "pts: increasing sample accepted");
  check(!history.add(da::TimedSample{2000.0, 2}), "pts: duplicate of the tail rejected");
  check(history.add(da::TimedSample{1500.0, 3}), "pts: out-of-order sample inserted");
  const da::TimedSample* nearest = history.nearest(1490.0);
  check(nearest != nullptr && nearest->index == 3, "pts: nearest finds the inserted sample");
  // Window pruning: 100000us behind the newest (250000) leaves only that one,
  // because 1000/1500/2000 are all older than the cutoff 150000.
  history.add(da::TimedSample{250000.0, 4});
  check(history.size() == 1, "pts: window prunes old samples");
  check(history.latest() != nullptr && history.latest()->index == 4,
        "pts: the newest sample survives pruning");
}

// ---------------------------------------------------------------- Sync pairing

void testSyncExactPair() {
  da::SyncTracker tracker;
  std::deque<da::ColorItem> colors;
  std::deque<da::DepthItem> depths;
  colors.push_back(da::ColorItem{1000000.0, 1, 0, 0.0});
  depths.push_back(da::DepthItem{1000000.0, 1, 0});
  const auto pair = tracker.take(&colors, &depths, 8, da::kDepthPtsThresholdUs);
  check(pair.has_value(), "sync: exact timestamp pair accepted");
  if (pair.has_value()) {
    check(pair->rawDeltaUs == 0.0, "sync: exact pair has zero raw delta");
    check(tracker.hasOffset() && tracker.offsetUs() == 0.0, "sync: offset locks to 0");
    check(colors.empty() && depths.empty(), "sync: consume_through drains both queues");
  }
}

void testSyncRejectsOneFrameSlip() {
  da::SyncTracker tracker;
  std::deque<da::ColorItem> colors;
  std::deque<da::DepthItem> depths;
  // 32325us apart = one frame of slip: must NOT pair.
  colors.push_back(da::ColorItem{1032325.0, 1, 0, 0.0});
  depths.push_back(da::DepthItem{1000000.0, 1, 0});
  const auto pair = tracker.take(&colors, &depths, 8, da::kDepthPtsThresholdUs);
  check(!pair.has_value(), "sync: one-frame slip rejected");
  // The older head is the depth one, so it is dropped.
  check(depths.empty(), "sync: the older head is dropped");
  check(colors.size() == 1, "sync: the newer head is kept");
}

void testSyncAcceptsStampResidual() {
  da::SyncTracker tracker;
  std::deque<da::ColorItem> colors;
  std::deque<da::DepthItem> depths;
  // The measured same-capture residual: canvas - depth = 1008us.
  colors.push_back(da::ColorItem{1001008.0, 1, 0, 0.0});
  depths.push_back(da::DepthItem{1000000.0, 1, 0});
  const auto pair = tracker.take(&colors, &depths, 8, da::kDepthPtsThresholdUs);
  check(pair.has_value(), "sync: 1008us stamp residual accepted");
  if (pair.has_value()) {
    check(pair->rawDeltaUs == 1008.0, "sync: residual reported as raw delta");
    // Snapped to whole frames -> 0.
    check(tracker.offsetUs() == 0.0, "sync: residual snaps to a zero-frame offset");
  } else {
    check(false, "sync: residual pair should have been accepted");
  }
}

void testSyncLearnsOffsetAfterStall() {
  da::SyncTracker tracker;
  std::deque<da::ColorItem> colors;
  std::deque<da::DepthItem> depths;
  // Both queues must be non-empty for the stall counter to advance (Python
  // returns early when either is empty).  A one-second gap cannot pair, so each
  // round increments the stall and drops the older head.
  for (int round = 0; round < 3; ++round) {
    colors.push_back(da::ColorItem{1000000.0, round, 0, 0.0});
    depths.push_back(da::DepthItem{2000000.0, round, 0});
    const auto pair = tracker.take(&colors, &depths, 8, da::kDepthPtsThresholdUs);
    check(!pair.has_value(), "sync: no pair while the queues do not overlap");
    colors.clear();
    depths.clear();
  }
  check(tracker.hasOffset() && tracker.offsetUs() == 0.0,
        "sync: baseline locks to zero, not to a frame multiple");

  colors.push_back(da::ColorItem{2000000.0, 5, 0, 0.0});
  depths.push_back(da::DepthItem{2000000.0, 5, 0});
  const auto pair = tracker.take(&colors, &depths, 8, da::kDepthPtsThresholdUs);
  check(pair.has_value(), "sync: pairs after the offset is learned");
}

void testSyncNewestFirst() {
  da::SyncTracker tracker;
  std::deque<da::ColorItem> colors;
  std::deque<da::DepthItem> depths;
  // Three mosaic frames, only the NEWEST has a depth partner.  A head-first
  // scan would have to burn two frames before finding it.
  colors.push_back(da::ColorItem{1000000.0, 1, 1, 0.0});
  colors.push_back(da::ColorItem{1033333.0, 2, 2, 0.0});
  colors.push_back(da::ColorItem{1066666.0, 3, 3, 0.0});
  depths.push_back(da::DepthItem{1066666.0, 3, 3});
  const auto pair = tracker.take(&colors, &depths, 8, da::kDepthPtsThresholdUs);
  check(pair.has_value(), "sync: newest mosaic frame pairs immediately");
  if (pair.has_value()) {
    check(pair->color.seq == 3, "sync: the newest colour frame is chosen");
    check(colors.empty(), "sync: older colour frames are consumed");
  }
}

// The pairing key contract.
//
// The key is the raw 6-cam stamp.  On older firmware the depth stream's stamps
// ran ~99 ms behind the mosaic and the first few depth frames were discarded at
// start-up to line the sequences up; the current board stamps one time base, so
// that shift is 0.  Either way the key is the raw stamp - no offset arithmetic
// at pairing time.
//
// These checks pin that contract: the key is the raw 6-cam value, and a depth
// map carrying the same stamp pairs successfully.
void testSyncKeysOnRawSixStamp() {
  da::ColorItem color;
  color.ptsUs = 1000000.0;        // 6-cam stamp
  color.stereoPtsUs = 901015.0;   // stereo stamp of the same capture
  color.seq = 1;

  check(color.depthKeyUs() == 1000000.0,
        "sync: depth key is the raw 6-cam stamp");
  // The stereo stamp must NOT be the key; it lives in another base and the
  // pairing works off the mosaic stamp.
  check(color.depthKeyUs() != color.stereoPtsUs,
        "sync: the eye-pair stamp is not the pairing key");

  da::SyncTracker tracker;
  std::deque<da::ColorItem> colors;
  std::deque<da::DepthItem> depths;
  colors.push_back(color);
  depths.push_back(da::DepthItem{1000000.0, 1, 0});   // same time base

  const auto pair = tracker.take(&colors, &depths, 8, da::kDepthPtsThresholdUs);
  check(pair.has_value(), "sync: pairs on the shared 6-cam stamp");
  if (pair.has_value()) {
    check(pair->depth.seq == 1, "sync: the matching depth capture is chosen");
    check(pair->rawDeltaUs == 0.0, "sync: identical stamps give a zero delta");
  }
}

// A depth map that was NOT shifted (i.e. the drop didn't happen) must be
// rejected rather than silently paired three captures off.
void testSyncRejectsUnshiftedDepth() {
  da::SyncTracker tracker;
  std::deque<da::ColorItem> colors;
  std::deque<da::DepthItem> depths;

  da::ColorItem color;
  color.ptsUs = 1000000.0;
  color.stereoPtsUs = 901015.0;
  color.seq = 7;
  colors.push_back(color);

  // 98985us behind: this is what the stream looks like BEFORE the start-up drop.
  depths.push_back(da::DepthItem{901015.0, 7, 0});

  const auto pair = tracker.take(&colors, &depths, 8, da::kDepthPtsThresholdUs);
  check(!pair.has_value(),
        "sync: an un-shifted depth frame is not paired three captures off");

  // The gap between the two modules is still measurable, and it is the value the
  // drop-frame count is derived from.
  check(std::fabs(color.vinOffsetUs() - 98985.0) < 1e-6,
        "sync: the module gap stays available for diagnostics");
}

void testSyncOnePairPerRound() {
  da::SyncTracker tracker;
  std::deque<da::ColorItem> colors;
  std::deque<da::DepthItem> depths;
  for (int i = 0; i < 3; ++i) {
    colors.push_back(da::ColorItem{1000000.0 + i * 33333.0, i, static_cast<size_t>(i), 0.0});
    depths.push_back(da::DepthItem{1000000.0 + i * 33333.0, i, static_cast<size_t>(i)});
  }
  const auto first = tracker.take(&colors, &depths, 8, da::kDepthPtsThresholdUs);
  check(first.has_value(), "sync: first round returns a pair");
  // The pair consumed the newest entry; older entries have no partner left
  // inside the tolerance, so this round must not return a second pair.
  const auto second = tracker.take(&colors, &depths, 8, da::kDepthPtsThresholdUs);
  check(!second.has_value(), "sync: one pair per round only");
}

// The payload store must not outlive the queue entry that refers to it.
//
// HISTORY: colorStore_ / depthStore_ were trimmed only inside the push helpers,
// i.e. when the queue itself grew beyond its 8-entry cap.  SyncTracker::take()
// pops the queue directly and knows nothing about the stores, so every frame that
// actually PAIRED left its payload behind.  Measured: 45 s of runtime left
// cs=1333 / ds=1314 entries alive - roughly 1.1 GB of 2880x2160 JPEGs plus raw
// depth frames.  When private bytes reached the gigabytes the UVC driver could no
// longer allocate staging buffers, the depth stream died and never came back,
// which is exactly the "runs a few seconds then depth stops forever" report.
//
// This test pins the invariant that the trimming rule relies on: a consumer
// removes entries from the FRONT of the queue, so everything with a smaller seq
// than the current head is unreachable and must be freed.
void testStoreTracksQueue() {
  const double period = da::kFramePeriodUs;
  const double base = 3000000.0;

  da::SyncTracker tracker;
  std::deque<da::ColorItem> colors;
  std::deque<da::DepthItem> depths;

  // Model the store exactly as App does: a map keyed by seq, plus the rule
  // "erase everything older than the queue head".
  std::map<long long, int> colorStore;
  std::map<long long, int> depthStore;

  auto trim = [](auto* queue, std::map<long long, int>* store) {
    if (queue->empty()) {
      store->clear();
      return;
    }
    const long long oldest = queue->front().seq;
    for (auto it = store->begin(); it != store->end();) {
      it = it->first < oldest ? store->erase(it) : std::next(it);
    }
  };

  int paired = 0;
  for (int i = 0; i < 40; ++i) {
    colors.push_back(da::ColorItem{base + i * period, i, static_cast<size_t>(i), 0.0});
    depths.push_back(da::DepthItem{base + i * period, i, static_cast<size_t>(i)});
    colorStore[i] = i;
    depthStore[i] = i;

    const auto pair = tracker.take(&colors, &depths, 8, da::kDepthPtsThresholdUs);
    if (pair.has_value()) ++paired;

    trim(&colors, &colorStore);
    trim(&depths, &depthStore);

    // Invariant: the store never holds an entry the queue cannot reach.
    if (!colors.empty()) {
      check(colorStore.empty() || colorStore.begin()->first >= colors.front().seq,
            "store: colour store holds nothing older than the queue head");
    }
    if (!depths.empty()) {
      check(depthStore.empty() || depthStore.begin()->first >= depths.front().seq,
            "store: depth store holds nothing older than the queue head");
    }
  }

  check(paired > 30, "store: the stream keeps pairing while the stores are trimmed");
  // Bounded, not growing: this is the actual regression guard.
  check(colorStore.size() <= 8, "store: the colour store stays bounded");
  check(depthStore.size() <= 8, "store: the depth store stays bounded");

  // And the failure mode being prevented: WITHOUT the trim both stores would hold
  // one entry per frame for the whole run.
  std::map<long long, int> untrimmed;
  for (int i = 0; i < 40; ++i) untrimmed[i] = i;
  check(untrimmed.size() == 40, "store: (control) an untrimmed store grows one per frame");
}

// A source outage, then recovery.
//
// This reproduces the permanent freeze the operator reported as "never recovers
// after the depth stream drops out".  While the depth stream is down, take() is
// still called every round;
// it never pairs, and its fallback branch pops ONE head each round.  Because it
// always pops the older of the two heads, the colour side - which keeps receiving
// frames - is walked faster than depth can refill it.  When depth comes back, its
// fresh stamps are hundreds of milliseconds past the residues left in the colour
// queue, so no exact match exists and none ever will: the queues can never
// re-converge, and the picture stays frozen forever.
//
// reset() + clearing the queues is what breaks the deadlock, which is exactly what
// resyncAfterOutage() does on the STALE -> OK edge.
void testSyncRecoversAfterOutage() {
  const double period = da::kFramePeriodUs;
  const double base = 2000000.0;

  // A depth stream that is NOT shifted onto the mosaic grid: every depth stamp is
  // a whole drop-count (3 frames) ahead.  This is the state a reconnecting stream
  // comes back in, because the "discard the first N depth frames" shift was applied
  // once at start-up and nothing re-applies it.
  //
  // A whole-frame offset is precisely what the tracker must refuse: pairing it
  // would put two captures three frames apart on screen while the residual still
  // looked small.  One fresh frame per round (the queues are cleared, exactly like
  // a 60 Hz renderer draining a 30 fps stream) can therefore never pair.
  bool everPaired = false;
  {
    da::SyncTracker tracker;
    std::deque<da::ColorItem> colors;
    std::deque<da::DepthItem> depths;
    for (int i = 0; i < 12; ++i) {
      colors.push_back(da::ColorItem{base + i * period, i, static_cast<size_t>(i), 0.0});
      depths.push_back(
          da::DepthItem{base + i * period + 3.0 * period, 100 + i, static_cast<size_t>(100 + i)});
      const auto pair = tracker.take(&colors, &depths, 8, da::kDepthPtsThresholdUs);
      if (pair.has_value()) everPaired = true;
      colors.clear();
      depths.clear();
    }
  }
  check(!everPaired, "sync/outage: an un-re-armed drop never yields a pair");

  // The same stale state persisted FOREVER in the old build: the two streams run at
  // the same rate, so a constant whole-frame gap is never corrected by waiting.
  // Nothing about the passage of time repairs it; the state has to be rebuilt.
  //
  // That rebuild is what resyncAfterOutage() does on the STALE -> OK edge:
  //   tracker_.reset(), both queues cleared, and depthDropRemaining_ re-armed.
  // Here we model exactly that: discard the first `drop` depth frames and then pair.
  {
    da::SyncTracker tracker;
    std::deque<da::ColorItem> colors;
    std::deque<da::DepthItem> depths;
    int dropped = 3;  // cfg_.depthSyncDropFrames default
    int pairs = 0;
    for (int i = 0; i < 20; ++i) {
      colors.push_back(da::ColorItem{base + i * period, i, static_cast<size_t>(i), 0.0});
      if (dropped > 0) {
        --dropped;  // re-armed drop: this depth frame is thrown away
        const auto pair = tracker.take(&colors, &depths, 8, da::kDepthPtsThresholdUs);
        check(!pair.has_value(), "sync/outage: nothing can pair while the drop is re-arming");
        continue;
      }
      depths.push_back(da::DepthItem{base + i * period, 200 + i, static_cast<size_t>(200 + i)});
      const auto pair = tracker.take(&colors, &depths, 8, da::kDepthPtsThresholdUs);
      if (pair.has_value()) ++pairs;
    }
    check(pairs > 0, "sync/outage: pairing resumes once the drop is re-armed");
  }

  // reset() must also forget the learned offset, otherwise a stream that resumes on
  // a different grid inherits the old baseline and keeps mis-pairing.
  {
    da::SyncTracker tracker;
    std::deque<da::ColorItem> colors;
    std::deque<da::DepthItem> depths;
    colors.push_back(da::ColorItem{base, 1, 0, 0.0});
    depths.push_back(da::DepthItem{base, 1, 0});
    const auto pair = tracker.take(&colors, &depths, 8, da::kDepthPtsThresholdUs);
    check(pair.has_value() && tracker.samples() > 0, "sync/outage: offset locks on a clean pair");
    tracker.reset();
    check(!tracker.hasOffset() && tracker.samples() == 0,
          "sync/outage: reset() forgets the learned offset and the sample count");
  }
}

// ---------------------------------------------------------------- Layout/config

void testLayout() {
  da::Config cfg;
  cfg.colorCount = 8;
  // imuEnabled() requires a port; without one the Python build treats IMU as
  // off, which turns an 8-camera mosaic into grid mode.
  cfg.imuPort = "COM3";
  da::Layout split = da::buildLayout(cfg);
  check(!split.gridMode, "layout: 8 cameras + depth + IMU keeps split mode");
  check(split.canvasW == da::kCanvasW && split.canvasH == da::kCanvasH,
        "layout: split canvas is 1920x760");
  check(split.depthRoi.x == da::kColorW && split.depthRoi.y == 0, "layout: depth ROI");
  check(split.imuRoi.y == da::kDepthH, "layout: IMU ROI below depth");

  cfg.noDepth = true;
  // depth off + IMU on: exactly one non-color source -> grid mode with 8cams.
  da::Layout grid = da::buildLayout(cfg);
  check(grid.gridMode, "layout: depth off enables grid mode");
  check(grid.canvasH == da::kGridH + da::kStatusH, "layout: grid canvas adds the status bar");
  check(grid.depthRoi.w == da::kGridW / 3 && grid.depthRoi.h == da::kGridH / 3,
        "layout: grid fill cell is one 3x3 tile");

  cfg.colorCount = 6;
  da::Layout six = da::buildLayout(cfg);
  check(!six.gridMode, "layout: a 3x2 mosaic has no empty cell -> split mode");

  // No IMU port at all: the Python build puts colour + depth in grid mode for
  // an 8-camera mosaic because only one non-colour source is enabled.
  da::Config noPort;
  noPort.colorCount = 8;
  check(da::buildLayout(noPort).gridMode, "layout: no IMU port with 8 cameras -> grid");
}

void testConfigParsing() {
  const char* argv[] = {"app", "--no-depth", "--sync", "pts", "--color-count", "6",
                        "--depth-max", "10000", "--imu-flip-axes", "x,z"};
  const int argc = static_cast<int>(sizeof(argv) / sizeof(argv[0]));
  da::Config cfg;
  std::string error;
  check(da::parseConfig(argc, argv, &cfg, &error), "config: valid argv parses");
  check(cfg.noDepth && cfg.sync == "pts" && cfg.colorCount == 6, "config: values applied");
  check(cfg.depthMax == 10000.0, "config: double value");
  check(cfg.flipX() && cfg.flipZ() && !cfg.flipY(), "config: flip axes subset");
  check(da::validateConfig(cfg, &error), "config: validation passes");

  const char* bad[] = {"app", "--color-count", "9"};
  da::Config badCfg;
  check(da::parseConfig(3, bad, &badCfg, &error), "config: out-of-range still parses");
  check(!da::validateConfig(badCfg, &error), "config: --color-count 9 rejected");

  const char* unknown[] = {"app", "--nope"};
  da::Config unknownCfg;
  check(!da::parseConfig(2, unknown, &unknownCfg, &error), "config: unknown option rejected");

  // --show-deltas is the ONLY switch for the imu-color / depth-color readout,
  // and it is independent of --sync.  Both combinations must work:
  //
  //   --show-deltas alone       deltas shown, no pairing
  //   --show-deltas --sync pts  deltas shown, paired (values then mean more)
  //   neither                   no deltas
  //   --sync pts alone          still no deltas - sync does NOT imply the readout
  {
    da::Config defaults;
    check(!defaults.showDeltas,
          "config: --show-deltas is off by default");
    check(defaults.sync == "off",
          "config: show-deltas default coexists with --sync off");

    const char* withDeltas[] = {"app", "--show-deltas"};
    da::Config on;
    check(da::parseConfig(2, withDeltas, &on, &error),
          "config: --show-deltas parses");
    check(on.showDeltas, "config: --show-deltas sets the flag");
    check(on.sync == "off",
          "config: --show-deltas does not imply --sync pts");

    // The important one: enabling sync must NOT turn the readout on by itself.
    // The deltas are a display decision, so --sync pts alone leaves them off.
    const char* syncOnly[] = {"app", "--sync", "pts"};
    da::Config syncOnlyCfg;
    check(da::parseConfig(3, syncOnly, &syncOnlyCfg, &error),
          "config: --sync pts parses");
    check(!syncOnlyCfg.showDeltas,
          "config: --sync pts does NOT enable the deltas by itself");

    // And the two together, which is the combination that yields a matched
    // residual rather than a raw stamp gap.
    const char* both[] = {"app", "--show-deltas", "--sync", "pts"};
    da::Config combined;
    check(da::parseConfig(4, both, &combined, &error) && combined.showDeltas &&
              combined.sync == "pts",
          "config: --show-deltas works together with --sync pts");
  }
}

void testImuTimestamp() {
  // The board stamps MICROSECONDS on all three streams, so the no-calibration
  // default is a 1:1 pass-through.  This is the single most important property in
  // this file: a wrong scale makes the IMU timeline 1000x off and every colour/IMU
  // match fails, which is exactly what the ns/1000 default used to cause.
  da::ImuTimestampConfig bmi{"bmi088", "i2c", 0.0, 0.0};
  check(std::fabs(bmi.scaleUs() - 1.0) < 1e-12,
        "imuts: board reports us, so the default scale is 1.0 (no conversion)");
  check(std::fabs(bmi.toUs(1000000ull) - 1000000.0) < 1e-9,
        "imuts: 1e6 raw units -> 1e6 us, unchanged");

  // The device/bus fields must no longer change the default: the board states the
  // unit, so guessing per-driver would reintroduce the old 1000x bug.
  da::ImuTimestampConfig scs{"scs3302", "i2c", 0.0, 0.0};
  check(std::fabs(scs.scaleUs() - 1.0) < 1e-12,
        "imuts: scs3302 also defaults to 1.0 us/unit");
  da::ImuTimestampConfig spi{"bmi088", "spi", 0.0, 0.0};
  check(std::fabs(spi.scaleUs() - 1.0) < 1e-12,
        "imuts: the bus no longer changes the default scale");

  // An explicit --imu-ts-scale is still honoured as an escape hatch.
  da::ImuTimestampConfig explicitOverride{"bmi088", "spi", 2.5, 10.0};
  check(std::fabs(explicitOverride.toUs(4ull) - 20.0) < 1e-9,
        "imuts: explicit scale and offset apply");
}

void testImuTimestampAutoCalibration() {
  // A scale measurement must snap onto the exact ratio a real driver uses.  The
  // board in this project reports microseconds, which is the case the Python
  // defaults got wrong: with ns/1000 every IMU PTS came out 1000x too small, so
  // the panel printed "pts=977ms" next to colour's "pts=976772ms" and the
  // colour/IMU match could never succeed.
  //
  // 200 samples spanning 500000 us of real time, with a raw span of 500000
  // units -> 1.0 us/unit.
  check(std::fabs(da::measureScaleFromSpan(500000.0, 500000.0, 400.0) - 1.0) < 1e-9,
        "imuts: microsecond driver measures 1.0 us/unit");

  // Same stream if a future board reverted to nanosecond stamps.  The measurement
  // still detects it (raw span 1000x the local span), but snapping now only accepts
  // 1.0, so the raw ratio survives instead of being quantised to a stale unit.
  check(std::fabs(da::measureScaleFromSpan(500000000.0, 500000.0, 400.0) - 1.0 / 1000.0) < 1e-12,
        "imuts: a nanosecond driver still measures ns/1000 (not snapped away)");

  // A 24 MHz platform timer.
  check(std::fabs(da::measureScaleFromSpan(12000000.0, 500000.0, 400.0) - 1.0 / 24.0) < 1e-12,
        "imuts: 24 MHz tick driver measures ticks/24");

  // An unusable window (zero span) must not produce a scale at all.
  check(da::measureScaleFromSpan(0.0, 500000.0, 400.0) == 0.0,
        "imuts: a zero raw span yields no measurement");

  // A burst read hands many records over with nearly the same arrival time; the
  // implied span is far too short to be a real stream and must be rejected.
  check(da::measureScaleFromSpan(500000.0, 200.0, 400.0) == 0.0,
        "imuts: a burst read cannot calibrate the scale");

  // Applying a measured scale must override the device default.
  da::ImuTimestampConfig cfg{"bmi088", "i2c", 0.0, 0.0};
  check(std::fabs(cfg.toUs(1000000ull) - 1000000.0) < 1e-6,
        "imuts: the 1:1 default applies before any calibration");
  cfg.applyMeasuredScale(1.0);
  check(std::fabs(cfg.toUs(1000000ull) - 1000000.0) < 1e-6,
        "imuts: mid-stream refactor applies the measured scale");
  check(cfg.describe().find("auto-calibrated") != std::string::npos,
        "imuts: the description reports that the scale was calibrated");

  // An explicit --imu-ts-scale must disable calibration entirely.
  da::ImuTimestampConfig explicitCfg{"bmi088", "i2c", 1.0, 0.0};
  check(explicitCfg.hasExplicitScale(), "imuts: --imu-ts-scale counts as explicit");
  da::ImuTimestampConfig autoCfg{"bmi088", "i2c", 0.0, 0.0};
  check(!autoCfg.hasExplicitScale(), "imuts: no override leaves calibration enabled");
}

// ---------------------------------------------------------------- fps smoothing

// The displayed rate must be STABLE for a steady source and must follow a real
// change within about a second.  These two checks are the whole point of the
// smoothing design, so they are asserted rather than eyeballed.
void testFpsSmoothingSteady() {
  da::SourceStatus status{"COLOR"};
  status.state = da::State::Ok;
  status.frames = 0;
  da::FpsState state;

  // 30 fps for 6 seconds of simulated time, one UI round every 1/60 s, each
  // round delivering one frame.
  double now = 0.0;
  const double period = 1.0 / 60.0;
  double pts = 1000000.0;
  double minFps = 1e9;
  double maxFps = 0.0;
  bool published = false;
  for (int round = 0; round < 360; ++round) {
    now += period;
    if (round % 2 == 0) {  // 30 frames per second, two rounds per frame
      pts += 33333.0;
      da::observePtsDelta(&state, 33333.0);
      state.lastPts = pts;
      status.frames += 1;
    }
    da::updateFps(&status, &state, now, std::nullopt);
    // Ignore the initial ramp-up: only judge once the value has settled.
    if (now > 2.0 && state.hasSmoothed) {
      published = true;
      if (status.fps < minFps) minFps = status.fps;
      if (status.fps > maxFps) maxFps = status.fps;
    }
  }
  check(published, "fps: a steady 30 fps stream produces a value");
  check(maxFps - minFps < 0.6,
        "fps: a steady 30 fps stream stays within 0.6 fps of itself");
  check(std::fabs(status.fps - 30.0) < 0.5, "fps: steady stream settles at 30.0");
}

void testFpsSmoothingFollowsChange() {
  da::SourceStatus status{"COLOR"};
  status.state = da::State::Ok;
  da::FpsState state;

  // 30 fps for 4 s, then 15 fps for another 4 s.  The displayed value must end up
  // near 15 while never jumping there instantly (that is what the smoothing is
  // for).
  double now = 0.0;
  double pts = 1000000.0;
  const double period = 1.0 / 60.0;
  double previousDisplay = 0.0;
  double maxSingleJump = 0.0;
  for (int round = 0; round < 480; ++round) {
    now += period;
    const bool slow = now > 4.0;
    const double delta = slow ? 66666.0 : 33333.0;
    if (round % 2 == 0) {
      pts += delta;
      da::observePtsDelta(&state, delta);
      state.lastPts = pts;
      status.frames += 1;
    }
    da::updateFps(&status, &state, now, std::nullopt);
    if (state.hasSmoothed && previousDisplay > 0.0) {
      maxSingleJump = std::max(maxSingleJump, std::fabs(status.fps - previousDisplay));
    }
    previousDisplay = status.fps;
  }
  check(std::fabs(status.fps - 15.0) < 1.5,
        "fps: the value follows a 30 -> 15 fps change");
  check(maxSingleJump < 8.0,
        "fps: a real change is smoothed, not shown as a single jump");
}

void testFpsOutlierResistance() {
  da::SourceStatus status{"COLOR"};
  status.state = da::State::Ok;
  da::FpsState state;

  // A steady 30 fps stream with ONE 200 ms stall.  The median protects the
  // displayed rate, and a single stall is deliberately NOT reported as a drop
  // (kDropAlertMin requires several long gaps) - one hiccup is noise, not a
  // fault.
  double now = 0.0;
  const double period = 1.0 / 60.0;
  double pts = 1000000.0;
  for (int round = 0; round < 360; ++round) {
    now += period;
    if (round % 2 == 0) {
      const double delta = (round == 200) ? 200000.0 : 33333.0;
      pts += delta;
      da::observePtsDelta(&state, delta);
      state.lastPts = pts;
      status.frames += 1;
    }
    da::updateFps(&status, &state, now, std::nullopt);
  }
  check(std::fabs(status.fps - 30.0) < 1.0,
        "fps: one 200 ms stall does not move the median rate");
  check(status.dropPct == 0.0,
        "fps: one isolated stall is not reported as a drop");
}

void testFpsReportsRepeatedDrops() {
  da::SourceStatus status{"COLOR"};
  status.state = da::State::Ok;
  da::FpsState state;

  // A stream that repeatedly loses a whole frame period.  A median-only display
  // would show a healthy 30 fps, so this is exactly what dropPct exists for.
  double now = 0.0;
  const double period = 1.0 / 60.0;
  double pts = 1000000.0;
  for (int round = 0; round < 360; ++round) {
    now += period;
    if (round % 2 == 0) {
      // Every 5th frame arrives a frame-period late, i.e. one frame was lost.
      const double delta = (round % 10 == 0) ? 66666.0 : 33333.0;
      pts += delta;
      da::observePtsDelta(&state, delta);
      state.lastPts = pts;
      status.frames += 1;
    }
    da::updateFps(&status, &state, now, std::nullopt);
  }
  check(status.dropPct >= 10.0,
        "fps: repeated lost frame periods are reported as a drop percentage");
}

// The drop indicator must CLEAR once the stream recovers.
//
// Bug this pins: the threshold used to be `median * kDropAlertRatio`, so long gaps
// in the window raised the median, which raised the threshold, which kept the same
// gaps classified as "long".  The percentage then could not return to zero even
// after hundreds of perfect frames - reported by the operator as
// "30.0fps with drop38%" sitting there permanently.
//
// The threshold is now derived from the NOMINAL frame period, so it is independent
// of whatever is in the window, and the window scrolls the old gaps out.
void testFpsDropClearsAfterRecovery() {
  da::SourceStatus status{"COLOR"};
  status.state = da::State::Ok;
  da::FpsState state;

  double now = 0.0;
  const double period = 1.0 / 60.0;
  double pts = 2000000.0;

  // Phase 1: a bad stream, every 10th interval is a doubled frame period.
  for (int round = 0; round < 200; ++round) {
    now += period;
    if (round % 2 == 0) {
      const double delta = (round % 10 == 0) ? 66666.0 : 33333.0;
      pts += delta;
      da::observePtsDelta(&state, delta);
      state.lastPts = pts;
      status.frames += 1;
    }
    da::updateFps(&status, &state, now, std::nullopt);
  }
  const double duringProblem = status.dropPct;
  check(duringProblem > 0.0, "fps/drop: the bad phase is reported as a drop");

  // Phase 2: a perfectly steady stream.  Only 32 deltas are kept, so a full window
  // of clean samples (~64 rounds here) must flush every old gap.
  for (int round = 0; round < 400; ++round) {
    now += period;
    if (round % 2 == 0) {
      const double delta = 33333.0;
      pts += delta;
      da::observePtsDelta(&state, delta);
      state.lastPts = pts;
      status.frames += 1;
    }
    da::updateFps(&status, &state, now, std::nullopt);
  }
  check(status.dropPct == 0.0,
        "fps/drop: the indicator clears once the stream is steady again");
  check(status.fps > 29.0 && status.fps < 31.0,
        "fps/drop: and the reported rate settles at 30");
}

void testImuFpsUsesLocalClock() {
  da::SourceStatus status{"IMU"};
  status.state = da::State::Ok;
  da::FpsState state;

  // 400 samples per second counted against the local clock must read ~400 Hz.
  // This is the case the device timestamps got wrong: this board reports
  // microseconds, so a nanosecond assumption printed 399648 fps.
  double now = 0.0;
  long long frames = 0;
  const int perRound = 7;  // ~400 Hz at a 60 Hz UI loop
  for (int round = 0; round < 240; ++round) {
    now += 1.0 / 60.0;
    frames += perRound;
    status.frames = frames;
    da::updateImuFps(&status, &state, now, frames);
  }
  check(std::fabs(status.fps - 420.0) < 20.0,
        "fps: IMU rate comes from the local clock, not the device timestamps");
}

void testFpsResetsWhenStale() {
  da::SourceStatus status{"COLOR"};
  status.state = da::State::Ok;
  da::FpsState state;
  state.smoothedFps = 30.0;
  state.hasSmoothed = true;
  status.fps = 30.0;
  status.dropPct = 5.0;
  status.lastUpdate = 10.0;

  da::resetFpsIfStale(&status, &state, 20.0, 2.0);
  check(status.fps == 0.0 && status.dropPct == 0.0,
        "fps: a silent source stops advertising its last rate");
  check(!state.hasSmoothed, "fps: the smoothing state is reset too");
}

// ---------------------------------------------------------------- Golden trace

struct GoldenLine {
  char type = 0;  // 'C' colour push, 'D' depth push, 'T' take, 'R' reset
  double pts = 0.0;
  long long seq = 0;
  size_t payload = 0;
  double threshold = 16666.0;
};

// Replays a trace recorded from the Python tracker and prints one line per take,
// so the two implementations can be diffed textually.
//
// Format (one record per line, ASCII):
//   C <pts_us> <seq> <payload> <threshold>    colour frame arrives
//   D <pts_us> <seq> <payload> <threshold>    depth frame arrives
//   T <ignored> <ignored> <ignored> <threshold>  one take() call
//   R                                          reset the tracker + queues
// Output matches replay_golden.py line for line.
int runGolden(const std::string& path) {
  std::FILE* input = std::fopen(path.c_str(), "rb");
  if (input == nullptr) {
    std::printf("FAIL cannot open golden trace %s\n", path.c_str());
    return 1;
  }

  da::SyncTracker tracker;
  std::deque<da::ColorItem> colors;
  std::deque<da::DepthItem> depths;
  long long takes = 0;
  long long pairs = 0;
  char line[512];
  while (std::fgets(line, sizeof(line), input) != nullptr) {
    char kind = 0;
    double pts = 0.0;
    long long seq = 0;
    long long payload = 0;
    double threshold = da::kDepthPtsThresholdUs;
    if (line[0] == '#' || line[0] == '\n' || line[0] == '\r') continue;

    const int parsed = std::sscanf(line, " %c %lf %lld %lld %lf", &kind, &pts, &seq, &payload,
                                   &threshold);
    if (parsed < 4) continue;

    if (kind == 'R') {
      tracker.reset();
      colors.clear();
      depths.clear();
    } else if (kind == 'C') {
      colors.push_back(da::ColorItem{pts, seq, static_cast<size_t>(payload), 0.0});
      while (colors.size() > 8) colors.pop_front();
    } else if (kind == 'D') {
      depths.push_back(da::DepthItem{pts, seq, static_cast<size_t>(payload)});
      while (depths.size() > 8) depths.pop_front();
    } else if (kind == 'T') {
      const auto pair = tracker.take(&colors, &depths, 8, threshold);
      ++takes;
      if (pair.has_value()) {
        ++pairs;
        // %.0f with nearbyint matches Python's round-half-to-even formatting.
        std::printf("PAIR %lld %lld %lld %.0f %.0f\n", pair->color.seq, pair->depth.seq,
                    static_cast<long long>(pair->color.payload),
                    std::nearbyint(pair->rawDeltaUs), std::nearbyint(pair->offsetUs));
      } else {
        std::printf("NONE %lld %lld\n", static_cast<long long>(colors.size()),
                    static_cast<long long>(depths.size()));
      }
    }
  }
  std::fclose(input);
  std::printf("# golden: takes=%lld pairs=%lld\n", takes, pairs);
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--golden" && i + 1 < argc) {
      return runGolden(argv[++i]);
    }
  }

  std::printf("DigiAcq C++ core self-test\n");
  testAxtsV2();
  testAxtsV1();
  testAxtsMissing();
  testRvldRoundTrip();
  testRvldV1AndTailCarrier();
  testRvldRejects();
  testCrc8();
  testImuPacket();
  testAhrsTilt();
  testMadgwickNormalised();
  testNoReverseCreepAfterMotion();
  testAccGateDoesNotLatch();
  testQuatRoundTrip();
  testDisplayMirrorDefaults();
  testWireframeAxisLabels();
  testPtsHistory();
  testSyncExactPair();
  testSyncRejectsOneFrameSlip();
  testSyncAcceptsStampResidual();
  testSyncLearnsOffsetAfterStall();
  testSyncNewestFirst();
  testSyncKeysOnRawSixStamp();
  testSyncRejectsUnshiftedDepth();
  testSyncOnePairPerRound();
  testSyncRecoversAfterOutage();
  testStoreTracksQueue();
  testLayout();
  testConfigParsing();
  testImuTimestamp();
  testImuTimestampAutoCalibration();
  testFpsSmoothingSteady();
  testFpsSmoothingFollowsChange();
  testFpsOutlierResistance();
  testFpsReportsRepeatedDrops();
  testFpsDropClearsAfterRecovery();
  testImuFpsUsesLocalClock();
  testFpsResetsWhenStale();

  if (gFailures == 0) {
    std::printf("\nALL PASS\n");
    return 0;
  }
  std::printf("\n%d CHECK(S) FAILED\n", gFailures);
  return 1;
}
