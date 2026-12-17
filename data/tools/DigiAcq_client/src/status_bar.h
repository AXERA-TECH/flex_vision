// Status bar at the bottom of the canvas.
//
// Ported 1:1 from draw_status_bar() in python_ref/DigiAcq_client.py, extended
// with the stereo eye-pair residual.
//
// Only the residuals that matter for sync validation are printed: absolute PTS
// values already appear on each panel, so repeating them here made the bar
// unreadable.
//
// Three residuals, all measured against the SAME reference (the 6-camera mosaic
// canvas) so they can be compared directly:
//   imu-color     nearest IMU sample vs the paired mosaic PTS
//   canvas-depth  mosaic vs depth map
//   canvas-stereo mosaic vs the stereo eye-pair time carried in AXTS ver 2
//
// The last one needs no matching at all: both numbers live in the same JPEG's
// APP15 segment, so they are inherently the same capture.  What it exposes is
// whether the board stamped them consistently - measured on this hardware the
// stereo eye-pair time is a constant 2 frames behind the mosaic time.
#pragma once

#include <string>
#include <vector>

#include <opencv2/core.hpp>

#include "constants.h"

namespace da {

// Short on purpose: the two residuals plus three source blocks already fill most
// of the 1920 px bar, and a longer hint got clipped off the right edge.
inline constexpr const char* kStatusHint = "q/ESC  s save";

void drawStatusBar(cv::Mat& canvas, const std::vector<SourceStatus>& statuses,
                   const std::string& syncText, const std::string& depthText,
                   const Rect& statusRoi, const std::string& hint = kStatusHint);

}  // namespace da
