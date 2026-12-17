#include "depth_carrier.h"

#include <cstring>

#include "rvl_decoder.h"

namespace da {
namespace {

// Mirrors the '<4sBBHHII' / '<4sBBHHIIIQ' struct formats in the Python parser.
struct HeaderFields {
  uint8_t version = 0;
  uint8_t bpp = 0;
  uint16_t width = 0;
  uint16_t height = 0;
  uint32_t rawBytes = 0;
  uint32_t rvlBytes = 0;
  uint32_t frameSeq = 0;
  uint64_t timestampUs = 0;
};

HeaderFields readHeaderV1(const uint8_t* p) {
  HeaderFields f;
  f.version = p[4];
  f.bpp = p[5];
  f.width = static_cast<uint16_t>(p[6] | (static_cast<uint16_t>(p[7]) << 8));
  f.height = static_cast<uint16_t>(p[8] | (static_cast<uint16_t>(p[9]) << 8));
  f.rawBytes = static_cast<uint32_t>(p[10]) | (static_cast<uint32_t>(p[11]) << 8) |
               (static_cast<uint32_t>(p[12]) << 16) | (static_cast<uint32_t>(p[13]) << 24);
  f.rvlBytes = static_cast<uint32_t>(p[14]) | (static_cast<uint32_t>(p[15]) << 8) |
               (static_cast<uint32_t>(p[16]) << 16) | (static_cast<uint32_t>(p[17]) << 24);
  return f;
}

}  // namespace

std::optional<DepthMeta> parseDepthHeader(const uint8_t* data, size_t size,
                                          size_t* payloadOffset) {
  if (data == nullptr) return std::nullopt;

  size_t headerOffset = 0;
  if (size >= 4 && std::memcmp(data, kRvldMagic, 4) == 0) {
    headerOffset = 0;
  } else {
    // MJPEG-tail carrier: JPEG EOI immediately followed by RVLD.
    bool found = false;
    for (size_t i = 0; i + 5 < size; ++i) {
      if (data[i] == 0xFF && data[i + 1] == 0xD9 && std::memcmp(data + i + 2, kRvldMagic, 4) == 0) {
        headerOffset = i + 2;
        found = true;
        break;
      }
    }
    if (!found) return std::nullopt;
  }

  if (headerOffset + kRvldHdrV1Size > size) return std::nullopt;
  HeaderFields fields = readHeaderV1(data + headerOffset);
  if (fields.version != 1 && fields.version != 2) return std::nullopt;
  if (fields.bpp != 16) return std::nullopt;
  // width * height * 2 must equal raw_bytes; a zero geometry is always bogus.
  if (fields.width == 0 || fields.height == 0) return std::nullopt;
  const uint64_t expectedRaw =
      static_cast<uint64_t>(fields.width) * fields.height * 2u;
  if (expectedRaw != fields.rawBytes) return std::nullopt;

  DepthMeta meta;
  meta.version = fields.version;
  meta.width = fields.width;
  meta.height = fields.height;
  meta.rawBytes = fields.rawBytes;
  meta.rvlBytes = fields.rvlBytes;

  if (fields.version == 2) {
    if (headerOffset + kRvldHdrV2Size > size) return std::nullopt;
    const uint8_t* p = data + headerOffset;
    meta.hasFrameSeq = true;
    meta.frameSeq = static_cast<uint32_t>(p[18]) | (static_cast<uint32_t>(p[19]) << 8) |
                    (static_cast<uint32_t>(p[20]) << 16) |
                    (static_cast<uint32_t>(p[21]) << 24);
    meta.hasTimestamp = true;
    meta.timestampUs = static_cast<uint64_t>(p[22]) | (static_cast<uint64_t>(p[23]) << 8) |
                       (static_cast<uint64_t>(p[24]) << 16) |
                       (static_cast<uint64_t>(p[25]) << 24) |
                       (static_cast<uint64_t>(p[26]) << 32) |
                       (static_cast<uint64_t>(p[27]) << 40) |
                       (static_cast<uint64_t>(p[28]) << 48) |
                       (static_cast<uint64_t>(p[29]) << 56);
    if (payloadOffset) *payloadOffset = headerOffset + kRvldHdrV2Size;
  } else {
    meta.hasFrameSeq = false;
    meta.hasTimestamp = false;
    if (payloadOffset) *payloadOffset = headerOffset + kRvldHdrV1Size;
  }
  return meta;
}

std::optional<DepthMeta> parseDepthFrame(const uint8_t* data, size_t size,
                                          std::vector<uint16_t>* outDepth) {
  size_t payloadOffset = 0;
  const std::optional<DepthMeta> header = parseDepthHeader(data, size, &payloadOffset);
  if (!header.has_value()) return std::nullopt;

  const DepthMeta& meta = header.value();
  if (payloadOffset + meta.rvlBytes > size) return std::nullopt;

  const size_t numPixels = static_cast<size_t>(meta.width) * meta.height;
  if (outDepth == nullptr) return meta;
  outDepth->resize(numPixels);
  if (rvl_decompress_bounded(data + payloadOffset, meta.rvlBytes, outDepth->data(),
                             numPixels) == 0) {
    return std::nullopt;
  }
  return meta;
}

}  // namespace da
