#include "status_bar.h"

#include <cmath>
#include <cstdio>
#include <string>

#include <opencv2/imgproc.hpp>

namespace da {
namespace {

cv::Scalar toScalar(Bgr c) { return cv::Scalar(c.b, c.g, c.r); }

int textWidth(const std::string& text, double scale, int thickness) {
  int baseline = 0;
  return cv::getTextSize(text, cv::FONT_HERSHEY_SIMPLEX, scale, thickness, &baseline).width;
}

// "COLOR OK 30.0fps" - the rate is the smoothed value from source_status, so it
// does not jump between frames.
//
// The rate is only shown when it is meaningful: a DISABLED source has no rate,
// and a starting one has not measured anything yet, so printing "0.0fps" for
// them would look like a fault.
std::string statusText(const SourceStatus& status, bool showFps) {
  std::string text = status.name + " " + stateName(status.state);
  if (!showFps) return text;

  if (status.fps > 0.05) {
    char buffer[32];
    // One decimal: 30 fps streams read as "30.0", 400 Hz IMU as "399.6".
    std::snprintf(buffer, sizeof(buffer), " %.1ffps", status.fps);
    text += buffer;
  }
  // Surface lost samples next to the rate.  A steady median cannot reveal a
  // burst of dropped frames, and without this "30 fps average with a 10-frame
  // hole" is indistinguishable from "steady 30 fps".
  if (status.dropPct >= 1.0) {
    char buffer[24];
    std::snprintf(buffer, sizeof(buffer), " drop%.0f%%", status.dropPct);
    text += buffer;
  }
  return text;
}

}  // namespace

void drawStatusBar(cv::Mat& canvas, const std::vector<SourceStatus>& statuses,
                   const std::string& syncText, const std::string& depthText,
                   const Rect& statusRoi, const std::string& hint) {
  const int x0 = statusRoi.x;
  const int y0 = statusRoi.y;
  const int w = statusRoi.w;
  const int h = statusRoi.h;
  if (w <= 0 || h <= 0) return;
  if (x0 < 0 || y0 < 0 || x0 + w > canvas.cols || y0 + h > canvas.rows) return;

  cv::Mat panel = canvas(cv::Rect(x0, y0, w, h));
  panel.setTo(toScalar(kColorStateBarBg));
  cv::line(canvas, cv::Point(x0, y0), cv::Point(x0 + w - 1, y0), toScalar(kColorBorder), 1);

  // The three source blocks sit in fixed slots instead of being packed by
  // measured text width: the rate text changes length as the digits change
  // ("30.0fps" vs "9.8fps"), and a packed layout made the whole bar shuffle
  // horizontally several times per second.
  const int slotWidth = kStatusSyncX / 3;
  for (size_t i = 0; i < statuses.size(); ++i) {
    const SourceStatus& status = statuses[i];
    const bool showFps = status.state != State::Disabled;
    const std::string text = statusText(status, showFps);
    const int cursor = 14 + static_cast<int>(slotWidth * i);
    cv::putText(canvas, text, cv::Point(cursor, y0 + 26), cv::FONT_HERSHEY_SIMPLEX, 0.55,
                toScalar(stateColor(status.state)), 1, cv::LINE_AA);
  }

  if (!syncText.empty()) {
    cv::putText(canvas, syncText, cv::Point(kStatusSyncX, y0 + 26),
                cv::FONT_HERSHEY_SIMPLEX, 0.5, toScalar(kColorTextDim), 1, cv::LINE_AA);
  }
  if (!depthText.empty()) {
    cv::putText(canvas, depthText, cv::Point(kStatusDepthX, y0 + 26),
                cv::FONT_HERSHEY_SIMPLEX, 0.5, toScalar(kColorTextDim), 1, cv::LINE_AA);
  }

  const int hintWidth = textWidth(hint, 0.5, 1);
  cv::putText(canvas, hint, cv::Point(w - hintWidth - 14, y0 + 26),
              cv::FONT_HERSHEY_SIMPLEX, 0.5, toScalar(kColorTextDim), 1, cv::LINE_AA);
}

}  // namespace da
