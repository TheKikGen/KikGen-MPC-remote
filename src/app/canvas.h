// Small antialiased software canvas (ARGB) with the primitives the UI needs.
// Shapes are rasterised with analytic edge coverage and text comes from the
// embedded DejaVuSans, hint-free but sub-pixel positioned and gamma-correct, so
// glyphs and shapes are smooth without a GPU.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace ui {

class Canvas {
 public:
  void resize(int width, int height);
  int width() const { return width_; }
  int height() const { return height_; }
  uint32_t* pixels() { return pixels_.data(); }
  const uint32_t* pixels() const { return pixels_.data(); }

  void clear(uint32_t color);
  void fillRect(int x, int y, int w, int h, uint32_t color);
  void fillRoundRect(int x, int y, int w, int h, int radius, uint32_t color);
  void strokeRect(int x, int y, int w, int h, uint32_t color, int thickness = 1);
  void fillCircle(int cx, int cy, int radius, uint32_t color);
  void line(int x0, int y0, int x1, int y1, uint32_t color, int thickness = 1);
  void triangle(float x0, float y0, float x1, float y1, float x2, float y2, uint32_t color);

  // Convex polygon, `pts` holds count (x,y) pairs in order.
  void fillConvexPoly(const float* pts, int count, uint32_t color);

  // Drawing bounds, intersected with the canvas; used to clip text fields.
  void setClipRect(int x, int y, int w, int h);
  void resetClip();

  // Draws ASCII text; `scale` 1.0 == 7 px tall.
  void text(int x, int y, const std::string& s, uint32_t color, float scale = 2.0f);
  int textWidth(const std::string& s, float scale = 2.0f) const;
  int textHeight(float scale = 2.0f) const;

  // Diagonal watermark: fills the rectangle with a repeating rotated `text`
  // (used for the "no connection" background, like the original interface).
  void fillWatermark(int x, int y, int w, int h, const std::string& text, uint32_t background,
                     uint32_t foreground, float angleDeg, float textScale, int cellW,
                     int cellH);

  // Writes the canvas as an 8-bit RGBA PNG (used by --ui-snapshot).
  bool savePng(const std::string& path) const;

  // Copies an RGB image (no scaling) at (dx,dy), clipped to the canvas.
  void drawRgb(const uint8_t* rgb, int sw, int sh, int dx, int dy);

 private:
  void blendPixel(int x, int y, uint32_t color);
  void blendCoverage(int x, int y, uint32_t color, float coverage);
  bool inClip(int x, int y) const;

  int width_ = 0;
  int height_ = 0;
  std::vector<uint32_t> pixels_;
  int clipX0_ = 0, clipY0_ = 0, clipX1_ = 0, clipY1_ = 0;
};

}  // namespace ui
