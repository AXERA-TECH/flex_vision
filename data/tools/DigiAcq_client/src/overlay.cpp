#include "overlay.h"

#include <algorithm>
#include <cstdio>
#include <string>

#include <opencv2/imgproc.hpp>

namespace da {
namespace {

cv::Scalar toScalar(Bgr c) { return cv::Scalar(c.b, c.g, c.r); }

void putCenterText(cv::Mat& image, const std::string& text, int centerY, double scale,
                   Bgr color, int thickness) {
  int baseline = 0;
  const cv::Size size =
      cv::getTextSize(text, cv::FONT_HERSHEY_SIMPLEX, scale, thickness, &baseline);
  const int x = image.cols > size.width ? (image.cols - size.width) / 2 : 0;
  cv::putText(image, text, cv::Point(x, centerY), cv::FONT_HERSHEY_SIMPLEX, scale,
              toScalar(color), thickness, cv::LINE_AA);
  (void)baseline;
}

}  // namespace

void drawPlaceholder(cv::Mat& canvas, const Rect& roi, const SourceStatus& status) {
  if (roi.w <= 0 || roi.h <= 0) return;
  if (roi.x < 0 || roi.y < 0 || roi.x + roi.w > canvas.cols || roi.y + roi.h > canvas.rows) {
    return;
  }
  cv::Mat panel = canvas(cv::Rect(roi.x, roi.y, roi.w, roi.h));
  panel.setTo(toScalar(kColorPanelBg));
  cv::rectangle(panel, cv::Point(0, 0), cv::Point(roi.w - 1, roi.h - 1),
                toScalar(kColorBorder), 1);

  const Bgr color = stateColor(status.state);
  const std::string title = status.name + " " + stateName(status.state);
  putCenterText(panel, title, roi.h / 2 - 8, 0.85, color, 2);

  if (!status.detail.empty()) {
    // Only the FIRST line goes on the panel.  Some details carry a full device
    // listing (see MfCapture::open), and drawing a multi-line blob in the middle
    // of a small panel just overlaps itself.
    std::string firstLine = status.detail;
    const size_t newline = firstLine.find('\n');
    if (newline != std::string::npos) firstLine = firstLine.substr(0, newline);
    // Truncate to what the panel can actually show at this scale.
    const size_t maxChars = static_cast<size_t>(std::max(16, roi.w / 9));
    if (firstLine.size() > maxChars) firstLine = firstLine.substr(0, maxChars - 3) + "...";
    putCenterText(panel, firstLine, roi.h / 2 + 26, 0.52, kColorTextDim, 1);
  }
}

void drawAttitudePanel(cv::Mat& canvas, const Rect& roi, const Quat& quat,
                       const Euler& attitude, const double accG[3], const double gyroDps[3],
                       const char* algorithm, const SourceStatus& status,
                       double staleSeconds, double ptsUs) {
  if (roi.w <= 0 || roi.h <= 0) return;
  if (roi.x < 0 || roi.y < 0 || roi.x + roi.w > canvas.cols || roi.y + roi.h > canvas.rows) {
    return;
  }
  cv::Mat panel = canvas(cv::Rect(roi.x, roi.y, roi.w, roi.h));
  panel.setTo(toScalar(kColorPanelBg));
  cv::rectangle(panel, cv::Point(0, 0), cv::Point(roi.w - 1, roi.h - 1),
                toScalar(kColorBorder), 1);

  const double q0 = quat.w, q1 = quat.x, q2 = quat.y, q3 = quat.z;
  const double rotation[3][3] = {
      {1 - 2 * (q2 * q2 + q3 * q3), 2 * (q1 * q2 - q0 * q3), 2 * (q1 * q3 + q0 * q2)},
      {2 * (q1 * q2 + q0 * q3), 1 - 2 * (q1 * q1 + q3 * q3), 2 * (q2 * q3 - q0 * q1)},
      {2 * (q1 * q3 - q0 * q2), 2 * (q2 * q3 + q0 * q1), 1 - 2 * (q1 * q1 + q2 * q2)},
  };
  const cv::Point origin(roi.w / 2, static_cast<int>(roi.h * 0.66));
  const double axisLength = std::min(roi.w, roi.h) * 0.30;

  // Screen mapping: Z is UP, Y is RIGHT, X comes TOWARDS the viewer (down-left).
  //
  // Z-up view: the board lies flat in the XY plane with sensor Z pointing at the
  // sky, so on screen Z is the vertical arrow.  Draw it any other way and a yaw
  // (a spin about the vertical) reads as a tilt, which an operator notices
  // immediately and cannot reconcile with the numbers beside it.
  //
  // WHY X POINTS DOWN-LEFT AND NOT UP-RIGHT.  In an axonometric drawing, an axis
  // drawn towards the upper right is read as going AWAY from the viewer.  With Y
  // right and Z up on screen, a right-handed sensor frame has
  //
  //     X = Y x Z      ->  X points TOWARDS the viewer
  //
  // so +X has to be drawn down-left.  Draw it up-right instead and the wireframe
  // becomes a MIRROR IMAGE: a spin about the vertical then appears to go the wrong
  // way, which reads exactly like a sign error in the attitude maths and is how a
  // correct frame ends up being "fixed" until it is broken.
  //
  // WHY THE DEPTH IS STEEP.  Two earlier versions made a level board look tilted:
  //   * an equal-ish skew (0.45 horizontal to 0.30 vertical) put the depth edge 34
  //     degrees off horizontal, so a board lying flat still read as a slanted
  //     parallelogram;
  //   * the box carried a tall Z edge (0.15), so a flat board was drawn as a chunky
  //     cube with visible top and bottom faces.
  // A steep depth edge plus a thin plate makes a level board read as level, which
  // is the only way "is it tilted?" can be answered by looking at it.
  const double kDepthRight = 0.14;  // horizontal travel of the depth axis
  const double kDepthUp = 0.30;     // vertical travel of the depth axis
  auto project = [&](double vx, double vy, double vz) {
    return cv::Point(static_cast<int>(origin.x + axisLength * (vy - kDepthRight * vx)),
                     static_cast<int>(origin.y - axisLength * (vz - kDepthUp * vx)));
  };

  // The board is a low box: thin enough to read as a flat board lying in the XY
  // plane, but with enough height to judge the tilt of the top face.  0.06 was too
  // flat to read comfortably; 0.15 drew a chunky cube that made a level board look
  // tilted.  0.12 is the middle ground.
  const double edgeX = 0.30;
  const double edgeY = 0.45;
  const double edgeZ = 0.12;
  cv::Point projected[8];
  int index = 0;
  for (int px = 0; px < 2; ++px) {
    for (int py = 0; py < 2; ++py) {
      for (int pz = 0; pz < 2; ++pz) {
        const double x = px ? edgeX : 0.0;
        const double y = py ? edgeY : 0.0;
        const double z = pz ? edgeZ : 0.0;
        projected[index++] = project(
            rotation[0][0] * x + rotation[0][1] * y + rotation[0][2] * z,
            rotation[1][0] * x + rotation[1][1] * y + rotation[1][2] * z,
            rotation[2][0] * x + rotation[2][1] * y + rotation[2][2] * z);
      }
    }
  }
  static const int kEdges[12][2] = {
      {0, 4}, {1, 5}, {2, 6}, {3, 7},   // parallel to X
      {0, 2}, {1, 3}, {4, 6}, {5, 7},   // parallel to Y
      {0, 1}, {2, 3}, {4, 5}, {6, 7},   // parallel to Z
  };
  for (const auto& edge : kEdges) {
    cv::line(panel, projected[edge[0]], projected[edge[1]], cv::Scalar(205, 205, 205), 2,
             cv::LINE_AA);
  }

  const cv::Point points[3] = {
      project(rotation[0][0], rotation[1][0], rotation[2][0]),
      project(rotation[0][1], rotation[1][1], rotation[2][1]),
      project(rotation[0][2], rotation[1][2], rotation[2][2]),
  };
  // points[i] is COLUMN i of the rotation matrix, i.e. where sensor axis i points
  // on screen.  project() maps axis 1 (Y) to the right, axis 2 (Z) up, and axis 0
  // (X) towards the viewer, so the labels are simply the axis names in index order.
  //
  // NOTE: the labels name the SENSOR axes.  If the IMU is mounted turned, the
  // quaternion has already been rotated by --imu-mount-rot before it reaches this
  // function, so column i here is where the sensor's axis i ends up on screen.
  // Never reorder these labels to compensate for a mounting offset - that is what
  // --imu-mount-rot is for, and mixing the two is how the {"Y","Z","X"} defect
  // survived three rounds of sign-flipping.
  const Bgr colors[3] = {Bgr{0, 0, 255}, Bgr{0, 220, 0}, Bgr{255, 80, 0}};  // X, Y, Z
  const char* labels[3] = {"X", "Y", "Z"};
  cv::circle(panel, origin, 5, cv::Scalar(230, 230, 230), -1);
  for (int i = 0; i < 3; ++i) {
    cv::arrowedLine(panel, origin, points[i], toScalar(colors[i]), 3, cv::LINE_AA, 0, 0.12);
    cv::putText(panel, labels[i], cv::Point(points[i].x + 8, points[i].y),
                cv::FONT_HERSHEY_SIMPLEX, 0.7, toScalar(colors[i]), 2, cv::LINE_AA);
  }

  char line[192];
  std::snprintf(line, sizeof(line), "%s  roll=%7.2f pitch=%7.2f yaw=%7.2f deg", algorithm,
                attitude.roll, attitude.pitch, attitude.yaw);
  cv::putText(panel, line, cv::Point(12, 26), cv::FONT_HERSHEY_SIMPLEX, 0.52,
              toScalar(kColorText), 1, cv::LINE_AA);

  std::snprintf(line, sizeof(line), "q=[%.4f %.4f %.4f %.4f]", q0, q1, q2, q3);
  cv::putText(panel, line, cv::Point(12, 50), cv::FONT_HERSHEY_SIMPLEX, 0.48,
              toScalar(kColorTextDim), 1, cv::LINE_AA);

  // Mirror the colour/depth metadata so all three sources can be compared frame
  // by frame when validating synchronisation.
  //
  // Printed in whole MICROSECONDS, matching the unit the board stamps in and the
  // unit the colour and depth panels now show.  Printing milliseconds made the
  // three panels disagree in presentation while holding identical values: the
  // board reports microseconds on every stream, so a millisecond readout was a
  // lossy re-encoding of the number rather than a different measurement.
  //
  // In --sync pts the caller passes the SHARED sync reference, so this line shows
  // the same number as the mosaic and depth panels.  The nearest-neighbour error
  // is not repeated here - the status bar reports it as `imu-color`.
  //
  // Font size is double the other panel text (0.96 vs 0.48).  This number is what
  // an operator reads while juggling the board and comparing against the depth
  // panel, so it is deliberately the most legible element in the panel.  The row
  // spacing above it is unchanged, so the baseline stays at y=74 and only the
  // glyph height grows; the wireframe below starts at roi.h*0.66 (y~222 at 336 px)
  // and is untouched.
  std::snprintf(line, sizeof(line), "pts=%lldus",
                static_cast<long long>(ptsUs));
  cv::putText(panel, line, cv::Point(12, 74), cv::FONT_HERSHEY_SIMPLEX, 0.96,
              toScalar(kColorTextDim), 1, cv::LINE_AA);

  if (accG != nullptr) {
    std::snprintf(line, sizeof(line), "ACC[g] %.3f %.3f %.3f", accG[0], accG[1], accG[2]);
    cv::putText(panel, line, cv::Point(12, roi.h - 40), cv::FONT_HERSHEY_SIMPLEX, 0.48,
                toScalar(kColorTextDim), 1, cv::LINE_AA);
  }
  if (gyroDps != nullptr) {
    std::snprintf(line, sizeof(line), "GYR[dps] %.2f %.2f %.2f", gyroDps[0], gyroDps[1],
                  gyroDps[2]);
    cv::putText(panel, line, cv::Point(12, roi.h - 16), cv::FONT_HERSHEY_SIMPLEX, 0.48,
                toScalar(kColorTextDim), 1, cv::LINE_AA);
  }

  if (status.state != State::Ok) {
    std::string label = stateName(status.state);
    if (status.state == State::Stale && staleSeconds > 0) {
      std::snprintf(line, sizeof(line), " %.1fs", staleSeconds);
      label += line;
    }
    cv::putText(panel, label, cv::Point(roi.w - 170, 26), cv::FONT_HERSHEY_SIMPLEX, 0.55,
                toScalar(stateColor(status.state)), 2, cv::LINE_AA);
  }
}

void dimPanel(cv::Mat& panel) {
  if (panel.empty()) return;
  // Python: (panel.astype(float32) * 0.45).astype(uint8) - truncation, not
  // rounding, so convertTo with no rounding flag matches it.  The temporary
  // avoids aliasing src and dst, which cv::Mat::convertTo does not support for
  // submatrix views.
  cv::Mat dimmed;
  panel.convertTo(dimmed, -1, 0.45);
  dimmed.copyTo(panel);
}

void drawStaleLabel(cv::Mat& panel, double seconds) {
  char text[64];
  std::snprintf(text, sizeof(text), "STALE %.1fs", seconds);
  cv::putText(panel, text, cv::Point(12, 26), cv::FONT_HERSHEY_SIMPLEX, 0.6,
              toScalar(stateColor(State::Stale)), 2, cv::LINE_AA);
}

}  // namespace da
