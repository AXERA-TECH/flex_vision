#include "depth_vis.h"

#include <opencv2/imgproc.hpp>

namespace da {

cv::Mat colorizeDepth(const std::vector<uint16_t>& depth, int width, int height,
                      double maxValue) {
  if (width <= 0 || height <= 0) return cv::Mat();
  const size_t expected = static_cast<size_t>(width) * static_cast<size_t>(height);
  if (depth.size() < expected) return cv::Mat();

  // View the flat buffer as an image without copying.
  const cv::Mat depthMat(height, width, CV_16U, const_cast<uint16_t*>(depth.data()));

  // convertScaleAbs saturates at 255 and truncates toward zero, exactly like the
  // Python `np.clip(... , 0, 255).astype(np.uint8)`.
  cv::Mat scaled;
  cv::convertScaleAbs(depthMat, scaled, 255.0 / maxValue);

  // depth == 0 maps to index 0 on its own (0 * alpha = 0), so no extra mask is
  // needed - verified against the Python implementation.
  cv::Mat out;
  cv::applyColorMap(scaled, out, cv::COLORMAP_JET);
  return out;
}

}  // namespace da
