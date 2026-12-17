#include "canvas.h"

namespace da {

void Canvas::reset(int width, int height, Bgr background) {
  background_ = cv::Scalar(background.b, background.g, background.r);
  if (image_.rows == height && image_.cols == width && image_.type() == CV_8UC3) {
    image_.setTo(background_);
    return;
  }
  image_.create(height, width, CV_8UC3);
  image_.setTo(background_);
}

void Canvas::clear() {
  if (!image_.empty()) image_.setTo(background_);
}

cv::Mat Canvas::roi(const Rect& rect) const {
  if (image_.empty() || rect.w <= 0 || rect.h <= 0) return cv::Mat();
  if (rect.x < 0 || rect.y < 0 || rect.x + rect.w > image_.cols ||
      rect.y + rect.h > image_.rows) {
    return cv::Mat();
  }
  return image_(cv::Rect(rect.x, rect.y, rect.w, rect.h));
}

}  // namespace da
