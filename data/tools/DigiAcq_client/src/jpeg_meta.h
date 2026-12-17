// JPEG segment scanner + AXTS (APP15) metadata parser.
//
// Ported 1:1 from parse_color_meta() in python_ref/_sync_mode.py and
// _scan_end()/take_jpeg_frame() in python_ref/jpeg_stream.py.
//
// Two hard-won details must not be "improved":
//   1. Never raw-search for FFD9.  The APP15 payload is arbitrary bytes and may
//      contain that sequence; a byte-wise scan also cost ~36 ms per 400 KB
//      frame, more than the whole 33 ms budget.
//   2. Skip D8 / 01 / D0..D7 with pos += 2.  Those markers carry no length
//      field, so treating them as length-prefixed desynchronises the scan.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>

namespace da {

// AXTS APP15 metadata.  The payload layout is:
//   offset 0  magic[4]        "AXTS"
//   offset 4  version (u8)    1 or 2
//   offset 5  reserved (u8)
//   offset 6  sequence (u32 LE)
//   offset 10 timestamp_us (u64 LE)   <- NOT 8-byte aligned
//   offset 18 stereo_pts_us (u64 LE)  <- version 2 only
inline constexpr size_t kAxtsSizeV1 = 18;
inline constexpr size_t kAxtsSizeV2 = 26;
inline constexpr uint8_t kAxtsMarker = 0xEF;  // APP15

struct ColorMeta {
  uint32_t sequence = 0;
  uint64_t timestampUs = 0;
  uint64_t stereoPtsUs = 0;  // 0 for version 1
  uint8_t version = 0;
};

// Parses the APP15 segment of a complete JPEG frame.
// Returns std::nullopt when the frame carries no AXTS metadata.
std::optional<ColorMeta> parseColorMeta(const uint8_t* jpeg, size_t size);

// Index just past EOI for a complete JPEG, or 0 when the frame is incomplete.
// Mirrors jpeg_stream._scan_end().
size_t scanJpegEnd(const uint8_t* data, size_t size);

// Little-endian field readers.  The AXTS payload is unaligned (the u64 lands on
// offset 10), so a natural struct or *(uint64_t*) cast would be undefined
// behaviour.  memcpy compiles to a single load on x86 and is always correct.
inline uint16_t readLe16(const uint8_t* p) {
  return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}
inline uint32_t readLe32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}
inline uint64_t readLe64(const uint8_t* p) {
  return static_cast<uint64_t>(readLe32(p)) |
         (static_cast<uint64_t>(readLe32(p + 4)) << 32);
}
inline uint16_t readBe16(const uint8_t* p) {
  return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

}  // namespace da
