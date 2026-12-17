// Panel overlays: placeholders, the attitude wireframe and the stale labels.
//
// Every drawing call is the same OpenCV call the Python reference makes
// (FONT_HERSHEY_SIMPLEX, LINE_AA, the same scales and thicknesses), because the
// validation strategy is a pixel-for-pixel screenshot comparison.
#pragma once

#include <opencv2/core.hpp>

#include "constants.h"
#include "quat.h"

namespace da {

// Big state label plus the reason, on a PANEL_BG rectangle with a 1px border.
// Python: draw_placeholder().
void drawPlaceholder(cv::Mat& canvas, const Rect& roi, const SourceStatus& status);

// 3-axis wireframe + numeric attitude for the IMU panel.
// Python: draw_attitude_panel().
//
// `ptsUs` is the timestamp printed on the panel.  In --sync pts the caller passes
// the SHARED sync reference (not the IMU sample's own stamp) so all three panels
// display the same number.  The per-source residual is deliberately NOT drawn
// here: the bottom status bar already reports it, and repeating it made the panel
// noisy.  Non-sync mode passes the IMU's own stamp and the panel is unchanged.
void drawAttitudePanel(cv::Mat& canvas, const Rect& roi, const Quat& quat,
                       const Euler& attitude, const double accG[3], const double gyroDps[3],
                       const char* algorithm, const SourceStatus& status,
                       double staleSeconds, double ptsUs);

// Multiply the panel by 0.45 (Python: dim_panel).
void dimPanel(cv::Mat& panel);

// "STALE 1.2s" in the top-left corner (Python: draw_stale_label).
void drawStaleLabel(cv::Mat& panel, double seconds);

}  // namespace da
