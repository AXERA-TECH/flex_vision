// JPEG decode at reduced scale.
//
// The Python reference decodes the 2880x2160 mosaic with
//     cv2.imdecode(buf, cv2.IMREAD_REDUCED_COLOR_4)
// which decodes at 1/4 scale straight from the DCT coefficients (~6% of a full
// decode).  REDUCED_2 needed ~35 ms on the target machine - slower than the
// 30 fps input - and stuttered.
//
// This module keeps that exact behaviour: same target size derivation, same
// "return nullopt instead of throwing", same BGR output order.
#pragma once

#include <cstdint>
#include <vector>

#include <opencv2/core.hpp>

namespace da {

// Decodes a JPEG at 1/4 scale.  Returns an empty Mat when the buffer is not a
// decodable image, mirroring `imdecode() is None`.
cv::Mat decodeQuarter(const uint8_t* jpeg, size_t size);

// Decodes a JPEG at full scale (used by the offline replay tool).
cv::Mat decodeFull(const uint8_t* jpeg, size_t size);

// cv2.resize(src, (w,h), interpolation=INTER_AREA) with the same-size guard the
// Python build uses: `if (src.size() != dst.size())`.  Without the guard the
// renderer paid a needless resize for every already-correct frame.
void fitInto(const cv::Mat& src, cv::Size size, int interpolation, cv::Mat* dst);

}  // namespace da
