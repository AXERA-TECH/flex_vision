#include "jpeg_meta.h"

#include <cstring>

namespace da {
namespace {

constexpr uint8_t kMarkerSoi = 0xD8;
constexpr uint8_t kMarkerEoi = 0xD9;
constexpr uint8_t kMarkerSos = 0xDA;
constexpr uint8_t kMarkerTem = 0x01;

bool hasNoLengthField(uint8_t marker) {
  return marker == kMarkerSoi || marker == kMarkerTem ||
         (marker >= 0xD0 && marker <= 0xD7);
}

}  // namespace

std::optional<ColorMeta> parseColorMeta(const uint8_t* jpeg, size_t size) {
  if (jpeg == nullptr || size < 4) return std::nullopt;

  size_t pos = 2;  // skip SOI
  while (pos + 4 <= size && jpeg[pos] == 0xFF) {
    const uint8_t marker = jpeg[pos + 1];
    if (marker == kMarkerEoi) break;
    if (hasNoLengthField(marker)) {
      pos += 2;
      continue;
    }
    const size_t length = readBe16(jpeg + pos + 2);  // big endian, includes itself
    if (length < 2 || pos + 2 + length > size) break;
    if (marker == kAxtsMarker && length - 2 >= kAxtsSizeV1) {
      const uint8_t* payload = jpeg + pos + 4;
      const size_t payloadLen = length - 2;
      const bool magicOk = std::memcmp(payload, "AXTS", 4) == 0;
      if (magicOk) {
        const uint8_t version = payload[4];
        if (version == 2 && payloadLen >= kAxtsSizeV2) {
          ColorMeta meta;
          meta.version = 2;
          meta.sequence = readLe32(payload + 6);
          meta.timestampUs = readLe64(payload + 10);
          meta.stereoPtsUs = readLe64(payload + 18);
          return meta;
        }
        if (version == 1) {
          ColorMeta meta;
          meta.version = 1;
          meta.sequence = readLe32(payload + 6);
          meta.timestampUs = readLe64(payload + 10);
          meta.stereoPtsUs = 0;  // version 1 has no eye-pair time
          return meta;
        }
      }
    }
    pos += 2 + length;
  }
  return std::nullopt;
}

size_t scanJpegEnd(const uint8_t* data, size_t size) {
  if (data == nullptr || size < 4) return 0;
  size_t pos = 2;  // skip SOI
  while (pos < size) {
    if (data[pos] != 0xFF) {
      ++pos;
      continue;
    }
    size_t markerAt = pos + 1;
    while (markerAt < size && data[markerAt] == 0xFF) ++markerAt;
    if (markerAt >= size) return 0;

    const uint8_t marker = data[markerAt];
    if (marker == kMarkerEoi) return markerAt + 1;
    if (hasNoLengthField(marker)) {
      pos = markerAt + 1;
      continue;
    }

    if (markerAt + 2 >= size) return 0;
    const size_t length = readBe16(data + markerAt + 1);
    if (length < 2) return 0;
    const size_t segmentEnd = markerAt + 1 + length;
    if (segmentEnd > size) return 0;

    if (marker == kMarkerSos) {
      // Byte stuffing guarantees no bare FF D9 inside the entropy data, so a
      // plain search is safe here - and it is the only fast option.
      for (size_t i = segmentEnd; i + 1 < size; ++i) {
        if (data[i] == 0xFF && data[i + 1] == kMarkerEoi) return i + 2;
      }
      return 0;
    }
    pos = segmentEnd;
  }
  return 0;
}

}  // namespace da
