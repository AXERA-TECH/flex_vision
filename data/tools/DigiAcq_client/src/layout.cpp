#include "layout.h"

#include <cstdio>

namespace da {

void colorGridShape(int cameraCount, int* columns, int* rows) {
  if (cameraCount <= 4) {
    *columns = 2;
    *rows = 2;
    return;
  }
  if (cameraCount <= 6) {
    *columns = 3;
    *rows = 2;
    return;
  }
  *columns = 3;
  *rows = 3;
}

Layout buildLayout(const Config& cfg) {
  Layout layout;
  const bool depthOn = cfg.depthEnabled();
  const bool imuOn = cfg.imuEnabled();
  int cameraCount = cfg.colorCount;
  if (cameraCount < 1) cameraCount = 1;
  if (cameraCount > 8) cameraCount = 8;

  int columns = 0;
  int rows = 0;
  colorGridShape(cameraCount, &columns, &rows);
  const bool hasEmpty = !cfg.noColor && cameraCount < columns * rows;

  if (hasEmpty && !(depthOn && imuOn)) {
    const int emptySlot = columns * rows - 1;
    const int tileW = kGridW / columns;
    const int tileH = kGridH / rows;
    layout.canvasW = kGridW;
    layout.canvasH = kGridH + kStatusH;
    layout.colorRoi = Rect{0, 0, kGridW, kGridH};
    layout.depthRoi = Rect{(emptySlot % columns) * tileW, (emptySlot / columns) * tileH,
                           tileW, tileH};
    layout.imuRoi = layout.depthRoi;
    layout.statusRoi = Rect{0, kGridH, kGridW, kStatusH};
    layout.gridMode = true;
    return layout;
  }

  layout.canvasW = kCanvasW;
  layout.canvasH = kCanvasH;
  layout.colorRoi = Rect{0, 0, kColorW, kColorH};
  layout.depthRoi = Rect{kColorW, 0, kDepthW, kDepthH};
  layout.imuRoi = Rect{kColorW, kDepthH, kImuW, kImuH};
  layout.statusRoi = Rect{0, kColorH, kCanvasW, kStatusH};
  layout.gridMode = false;
  return layout;
}

std::string describeLayout(const Layout& layout) {
  char text[160];
  if (layout.gridMode) {
    std::snprintf(text, sizeof(text), "layout: grid %dx%d color, fill cell at (%d,%d) %dx%d",
                  layout.colorRoi.w, layout.colorRoi.h, layout.depthRoi.x,
                  layout.depthRoi.y, layout.depthRoi.w, layout.depthRoi.h);
  } else {
    std::snprintf(text, sizeof(text), "layout: split (color + depth/IMU side panels)");
  }
  return text;
}

}  // namespace da
