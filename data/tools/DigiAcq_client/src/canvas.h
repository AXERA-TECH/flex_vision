// Reusable BGR canvas.
//
// The Python build allocates np.full((h, w, 3), BACKGROUND) every UI frame -
// 1920x1120 = 6.5 MB per frame - and the rewrite guide calls that out as a
// measured cost.  Here the buffer is allocated once and reset with setTo(),
// which is the same picture for a fraction of the work.
#pragma once

#include <opencv2/core.hpp>

#include "constants.h"

namespace da {

class Canvas {
 public:
  void reset(int width, int height, Bgr background);
  void clear();  // repaint the background without reallocating

  cv::Mat& image() { return image_; }
  const cv::Mat& image() const { return image_; }

  // Sub-view for a panel; the returned Mat shares memory with the canvas, so
  // writing to it updates the canvas (Python: canvas[y:y+h, x:x+w]).
  cv::Mat roi(const Rect& rect) const;

  int width() const { return image_.cols; }
  int height() const { return image_.rows; }

 private:
  cv::Mat image_;
  cv::Scalar background_{0, 0, 0};
};

}  // namespace da
