// RVLD depth carrier: header scan + RVL payload decompression.
//
// Ported 1:1 from parse_depth_header()/parse_depth_frame() in
// python_ref/uvc_depth_receiver.py.  The decompressor itself is the untouched
// python_ref/rvl_decoder.c (4-bit VLE + 32-bit zigzag), so no format detail is
// re-derived here.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace da {

inline constexpr size_t kRvldHdrV1Size = 18;
inline constexpr size_t kRvldHdrV2Size = 30;
inline constexpr char kRvldMagic[4] = {'R', 'V', 'L', 'D'};

struct DepthMeta {
  uint8_t version = 1;
  uint16_t width = 0;
  uint16_t height = 0;
  uint32_t rawBytes = 0;
  uint32_t rvlBytes = 0;
  bool hasFrameSeq = false;
  uint32_t frameSeq = 0;
  bool hasTimestamp = false;
  // MICROSECONDS, straight from the RVLD header.
  //
  // This used to be called timestampNs and was divided by 1000 at every use, on
  // the assumption that the board stamped depth in nanoseconds while colour used
  // microseconds.  The board now reports MICROSECONDS on all three streams
  // (colour, depth, IMU), so the division is gone and the field is named for what
  // it actually holds.  Dividing it again would put depth 1000x behind colour and
  // every pair would be rejected.
  uint64_t timestampUs = 0;
};

// Header only - no decompression.  Returns std::nullopt when the frame carries
// no usable RVLD header.  Both carriers are accepted:
//   - raw YUY2: the frame starts with RVLD and is zero-padded
//   - MJPEG tail: JPEG EOI immediately followed by RVLD (offline compatibility)
// `payloadOffset` receives the offset of the RVL payload.
std::optional<DepthMeta> parseDepthHeader(const uint8_t* data, size_t size,
                                          size_t* payloadOffset);

// Full parse: header + RVL decompression into `outDepth` (width*height u16).
// Returns std::nullopt when the header is invalid, the payload is truncated or
// the decompressor rejects the stream (it returns 0 on any malformed VLE).
std::optional<DepthMeta> parseDepthFrame(const uint8_t* data, size_t size,
                                           std::vector<uint16_t>* outDepth);

}  // namespace da
