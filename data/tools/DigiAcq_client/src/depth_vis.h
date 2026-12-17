// Depth visualisation: disparity Q4 -> uint8 -> JET colour map.
//
// Ported 1:1 from colorize_depth() in python_ref/DigiAcq_client.py.  The scale
// is FIXED (--depth-max, default 2048): a per-frame max() normalisation makes
// the palette jump whenever a noisy or invalid pixel changes the peak.
//
// Digits are truncated, not rounded, matching the Python
//     clip(depth.astype(float32) * (255.0 / max_value), 0, 255).astype(uint8)
// so a pixel comparison stays within +-1 LSB.
#pragma once

#include <cstdint>
#include <vector>

#include <opencv2/core.hpp>

namespace da {

// `depth` is width*height uint16 disparity; the output is a height x width BGR
// image painted with COLORMAP_JET.
cv::Mat colorizeDepth(const std::vector<uint16_t>& depth, int width, int height,
                      double maxValue);

}  // namespace da
