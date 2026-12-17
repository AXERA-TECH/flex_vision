#include "jpeg_decode.h"

#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

namespace da {

cv::Mat decodeQuarter(const uint8_t* jpeg, size_t size) {
  if (jpeg == nullptr || size == 0) return cv::Mat();
  const cv::Mat buffer(1, static_cast<int>(size), CV_8U, const_cast<uint8_t*>(jpeg));
  // IMREAD_REDUCED_COLOR_4 is what the tested Python build uses; changing it
  // changes both the frame rate and the picture softness.
  return cv::imdecode(buffer, cv::IMREAD_REDUCED_COLOR_4);
}

cv::Mat decodeFull(const uint8_t* jpeg, size_t size) {
  if (jpeg == nullptr || size == 0) return cv::Mat();
  const cv::Mat buffer(1, static_cast<int>(size), CV_8U, const_cast<uint8_t*>(jpeg));
  return cv::imdecode(buffer, cv::IMREAD_COLOR);
}

void fitInto(const cv::Mat& src, cv::Size size, int interpolation, cv::Mat* dst) {
  if (dst == nullptr || src.empty()) return;
  if (src.cols == size.width && src.rows == size.height) {
    src.copyTo(*dst);
    return;
  }
  cv::resize(src, *dst, size, 0.0, 0.0, interpolation);
}

}  // namespace da
