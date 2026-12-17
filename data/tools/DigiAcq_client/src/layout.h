// Panel layout: split layout, or grid layout when one non-color source is off.
//
// Ported 1:1 from build_layout()/color_grid_shape() in
// python_ref/DigiAcq_client.py.  The layout is fixed at launch; a device
// plug/unplug never moves the panels.
#pragma once

#include "app_config.h"
#include "constants.h"

namespace da {

struct Layout {
  int canvasW = kCanvasW;
  int canvasH = kCanvasH;
  Rect colorRoi;
  Rect depthRoi;
  Rect imuRoi;
  Rect statusRoi;
  bool gridMode = false;
};

// Board mosaic columns/rows for a given colour camera count.
// <=4: 2x2, <=6: 3x2, otherwise 3x3.
void colorGridShape(int cameraCount, int* columns, int* rows);

Layout buildLayout(const Config& cfg);

// "split (color + depth/IMU side panels)" or the grid description, printed once
// at startup exactly like the Python build does.
std::string describeLayout(const Layout& layout);

}  // namespace da
