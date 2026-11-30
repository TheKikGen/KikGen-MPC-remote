#include "app/canvas.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "stb/stb_image_write.h"
#include "stb/stb_truetype.h"

// The UI font (DejaVuSans) is compiled into the binary, so no font file is
// needed at run time.
extern const unsigned char kUiFontData[];
extern const unsigned int kUiFontDataLen;

namespace ui {
namespace {

inline float clamp01(float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }

inline int alphaOf(uint32_t c) { return int(c >> 24); }
inline int redOf(uint32_t c) { return int((c >> 16) & 0xff); }
inline int greenOf(uint32_t c) { return int((c >> 8) & 0xff); }
inline int blueOf(uint32_t c) { return int(c & 0xff); }

// Blending is done in linear light: sRGB values are converted with a lookup
// table, mixed, then converted back.  Blending directly in sRGB is what makes
// antialiased edges look dark and "dirty" at small sizes.
struct GammaTables {
  float toLinear[256];
  unsigned char fromLinear[4096 + 1];
  GammaTables() {
    for (int i = 0; i < 256; ++i) {
      float c = float(i) / 255.0f;
      toLinear[i] = std::pow(c, 2.2f);
    }
    for (int i = 0; i <= 4096; ++i) {
      float c = float(i) / 4096.0f;
      float v = std::pow(std::max(0.0f, std::min(1.0f, c)), 1.0f / 2.2f);
      fromLinear[i] = (unsigned char)(v * 255.0f + 0.5f);
    }
  }
  inline unsigned char encode(float linear) const {
    if (linear <= 0.0f) return 0;
    int i = int(linear * 4096.0f + 0.5f);
    if (i > 4096) i = 4096;
    return fromLinear[i];
  }
};

const GammaTables& gammaTables() {
  static GammaTables tables;
  return tables;
}

// Source-over with an extra coverage factor (0..1).
inline uint32_t blend(uint32_t dst, uint32_t src, float coverage) {
  int sa = int(float(alphaOf(src)) * coverage + 0.5f);
  if (sa <= 0) return dst;
  if (sa >= 255) return 0xff000000u | (src & 0x00ffffffu);
  const GammaTables& g = gammaTables();
  const float a = float(sa) / 255.0f;
  const float ia = 1.0f - a;
  auto mix = [&](int sc, int dc) -> uint32_t {
    const float v = g.toLinear[sc & 0xff] * a + g.toLinear[dc & 0xff] * ia;
    return uint32_t(g.encode(v)) << 0;
  };
  const uint32_t r = mix(redOf(src), redOf(dst));
  const uint32_t gg = mix(greenOf(src), greenOf(dst));
  const uint32_t b = mix(blueOf(src), blueOf(dst));
  return 0xff000000u | (r << 16) | (gg << 8) | b;
}

inline float distanceToSegment(float px, float py, float ax, float ay, float bx, float by) {
  float vx = bx - ax;
  float vy = by - ay;
  float len2 = vx * vx + vy * vy;
  float t = 0.0f;
  if (len2 > 1e-6f) t = clamp01(((px - ax) * vx + (py - ay) * vy) / len2);
  float dx = px - (ax + t * vx);
  float dy = py - (ay + t * vy);
  return std::sqrt(dx * dx + dy * dy);
}

// --------------------------------------------------------------- font engine
struct GlyphKey {
  int size;
  int codepoint;
  int subX;  // quarter-pixel offsets applied when the glyph was rasterised
  int subY;
  bool operator<(const GlyphKey& o) const {
    if (size != o.size) return size < o.size;
    if (codepoint != o.codepoint) return codepoint < o.codepoint;
    if (subX != o.subX) return subX < o.subX;
    return subY < o.subY;
  }
};

struct Glyph {
  int w = 0, h = 0, xoff = 0, yoff = 0;
  float advance = 0.0f;
  std::vector<unsigned char> bitmap;
};

struct FontEngine {
  stbtt_fontinfo info{};
  bool ready = false;
  bool system = false;
  std::map<GlyphKey, Glyph> cache;

  const Glyph& glyph(int size, int codepoint, int subX, int subY) {
    GlyphKey key{size, codepoint, subX, subY};
    auto it = cache.find(key);
    if (it != cache.end()) return it->second;
    Glyph g;
    if (ready) {
      const float scale = stbtt_ScaleForPixelHeight(&info, float(size));
      int advance = 0, lsb = 0;
      stbtt_GetCodepointHMetrics(&info, codepoint, &advance, &lsb);
      g.advance = float(advance) * scale;

      // Rasterise at 4x and box-filter down in linear light: the coverage that
      // comes out matches what a hinted rasteriser produces much more closely
      // than sampling a 1x bitmap (stems keep an even weight at 11-13 px).
      int super = size <= 20 ? 2 : 1;
      if (const char* env = std::getenv("MPC_UI_SUPER")) {
        const int v = std::atoi(env);
        if (v >= 1 && v <= 8) super = v;
      }
      const float superScale = stbtt_ScaleForPixelHeight(&info, float(size * super));
      int w = 0, h = 0, xoff = 0, yoff = 0;
      // Both sub-pixel phases are baked into the bitmap, so every glyph of a
      // run shares the same baseline phase; without the vertical one the
      // letters visibly wander up and down ("wave" effect).
      unsigned char* bitmap = stbtt_GetCodepointBitmapSubpixel(
          &info, superScale, superScale, float(subX) * 0.25f * float(super),
          float(subY) * 0.25f * float(super), codepoint, &w, &h, &xoff, &yoff);
      if (bitmap) {
        const int dw = (w + super - 1) / super;
        const int dh = (h + super - 1) / super;
        g.w = dw;
        g.h = dh;
        // Nearest, not truncation: a systematic floor() bias shifts every
        // glyph slightly down by a different amount, which reads as a wave.
        g.xoff = int(std::llround(double(xoff) / double(super)));
        g.yoff = int(std::llround(double(yoff) / double(super)));
        g.bitmap.assign(size_t(dw) * size_t(dh), 0);
        const GammaTables& gt = gammaTables();
        // Slight contrast: keeps the stems from looking washed out after the
        // downsample without visibly thinning them.
        static const float kStemGamma = 1.10f;
        for (int row = 0; row < dh; ++row) {
          for (int col = 0; col < dw; ++col) {
            float sum = 0.0f;
            int n = 0;
            for (int sy = 0; sy < super; ++sy) {
              const int yy = row * super + sy;
              if (yy >= h) break;
              const unsigned char* src = bitmap + size_t(yy) * size_t(w);
              for (int sx = 0; sx < super; ++sx) {
                const int xx = col * super + sx;
                if (xx >= w) break;
                sum += gt.toLinear[src[xx]];
                ++n;
              }
            }
            if (!n) continue;
            float coverage = sum / float(n);
            coverage = std::pow(std::max(0.0f, std::min(1.0f, coverage)), kStemGamma);
            g.bitmap[size_t(row) * size_t(dw) + size_t(col)] = gt.encode(coverage);
          }
        }
        stbtt_FreeBitmap(bitmap, nullptr);
      }
    }
    return cache.emplace(key, std::move(g)).first->second;
  }
};

// The original application uses the platform's default UI font (Verdana on
// Windows, where it ships).  We use it when the system has it, and fall back to
// the embedded DejaVuSans everywhere else, so the text metrics match the
// original on Windows without shipping a proprietary font.
bool loadSystemFont(std::vector<unsigned char>& out) {
  std::vector<std::string> candidates;
#if defined(_WIN32)
  const char* windir = std::getenv("WINDIR");
  if (!windir) windir = "C:\\Windows";
  candidates.push_back(std::string(windir) + "\\Fonts\\verdana.ttf");
  candidates.push_back(std::string(windir) + "\\Fonts\\tahoma.ttf");
  candidates.push_back(std::string(windir) + "\\Fonts\\segoeui.ttf");
#else
  const char* home = std::getenv("HOME");
  if (home) {
    candidates.push_back(std::string(home) + "/.fonts/verdana.ttf");
    candidates.push_back(std::string(home) + "/.local/share/fonts/verdana.ttf");
  }
  candidates.push_back("/usr/share/fonts/truetype/msttcorefonts/Verdana.ttf");
  candidates.push_back("/usr/share/fonts/truetype/msttcorefonts/verdana.ttf");
  candidates.push_back("/usr/share/fonts/truetype/msttcorefonts/Tahoma.ttf");
  candidates.push_back("/usr/share/fonts/TTF/Verdana.ttf");
#endif
  for (const std::string& path : candidates) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) continue;
    std::fseek(f, 0, SEEK_END);
    const long size = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (size > 1024 && size < 8 * 1024 * 1024) {
      out.resize(size_t(size));
      const size_t got = std::fread(out.data(), 1, out.size(), f);
      out.resize(got);
      std::fclose(f);
      if (got == size_t(size)) return true;
    } else {
      std::fclose(f);
    }
  }
  return false;
}

FontEngine& fontEngine() {
  static FontEngine engine;
  static std::vector<unsigned char> systemFont;
  if (!engine.ready) {
    if (loadSystemFont(systemFont) && !systemFont.empty() &&
        stbtt_InitFont(&engine.info, systemFont.data(), stbtt_GetFontOffsetForIndex(
                                                      systemFont.data(), 0))) {
      engine.ready = true;
      engine.system = true;
    } else if (kUiFontDataLen > 0) {
      const int offset = stbtt_GetFontOffsetForIndex(kUiFontData, 0);
      if (offset >= 0 && stbtt_InitFont(&engine.info, kUiFontData, offset)) engine.ready = true;
    }
  }
  return engine;
}

int pixelSizeFor(float scale) {
  int size = int(9.0f * (scale > 0.0f ? scale : 2.0f) + 0.5f);
  if (size < 7) size = 7;
  if (size > 96) size = 96;
  return size;
}

// Decodes one UTF-8 code point, advancing `i`.
int nextCodepoint(const std::string& s, size_t& i) {
  const unsigned char c = static_cast<unsigned char>(s[i]);
  if (c < 0x80) {
    ++i;
    return c;
  }
  int extra = 0, cp = 0;
  if ((c & 0xE0) == 0xC0) {
    extra = 1;
    cp = c & 0x1F;
  } else if ((c & 0xF0) == 0xE0) {
    extra = 2;
    cp = c & 0x0F;
  } else if ((c & 0xF8) == 0xF0) {
    extra = 3;
    cp = c & 0x07;
  } else {
    ++i;
    return '?';
  }
  if (i + size_t(extra) >= s.size()) {
    i = s.size();
    return '?';
  }
  for (int k = 0; k < extra; ++k) {
    const unsigned char cc = static_cast<unsigned char>(s[i + 1 + size_t(k)]);
    if ((cc & 0xC0) != 0x80) {
      ++i;
      return '?';
    }
    cp = (cp << 6) | (cc & 0x3F);
  }
  i += size_t(extra) + 1;
  return cp;
}

}  // namespace

void Canvas::resize(int width, int height) {
  width_ = width;
  height_ = height;
  pixels_.assign(size_t(width) * size_t(height), 0xff000000u);
  resetClip();
}

void Canvas::resetClip() {
  clipX0_ = 0;
  clipY0_ = 0;
  clipX1_ = width_;
  clipY1_ = height_;
}

void Canvas::setClipRect(int x, int y, int w, int h) {
  clipX0_ = std::max(clipX0_, x);
  clipY0_ = std::max(clipY0_, y);
  clipX1_ = std::min(clipX1_, x + w);
  clipY1_ = std::min(clipY1_, y + h);
  if (clipX1_ < clipX0_) clipX1_ = clipX0_;
  if (clipY1_ < clipY0_) clipY1_ = clipY0_;
}

bool Canvas::inClip(int x, int y) const {
  return x >= clipX0_ && y >= clipY0_ && x < clipX1_ && y < clipY1_;
}

void Canvas::blendPixel(int x, int y, uint32_t color) {
  blendCoverage(x, y, color, 1.0f);
}

void Canvas::blendCoverage(int x, int y, uint32_t color, float coverage) {
  if (coverage <= 0.0f || !inClip(x, y)) return;
  uint32_t& dst = pixels_[size_t(y) * size_t(width_) + size_t(x)];
  dst = blend(dst, color, coverage);
}

void Canvas::clear(uint32_t color) {
  std::fill(pixels_.begin(), pixels_.end(), color);
}

void Canvas::fillRect(int x, int y, int w, int h, uint32_t color) {
  const int x0 = std::max(clipX0_, x);
  const int y0 = std::max(clipY0_, y);
  const int x1 = std::min(clipX1_, x + w);
  const int y1 = std::min(clipY1_, y + h);
  for (int yy = y0; yy < y1; ++yy) {
    uint32_t* row = pixels_.data() + size_t(yy) * size_t(width_);
    for (int xx = x0; xx < x1; ++xx) row[xx] = blend(row[xx], color, 1.0f);
  }
}

void Canvas::fillCircle(int cx, int cy, int radius, uint32_t color) {
  if (radius <= 0) return;
  const float r = float(radius);
  const int x0 = std::max(clipX0_, cx - radius - 1);
  const int y0 = std::max(clipY0_, cy - radius - 1);
  const int x1 = std::min(clipX1_, cx + radius + 2);
  const int y1 = std::min(clipY1_, cy + radius + 2);
  for (int y = y0; y < y1; ++y) {
    float py = float(y) + 0.5f - float(cy);
    for (int x = x0; x < x1; ++x) {
      float px = float(x) + 0.5f - float(cx);
      float dist = std::sqrt(px * px + py * py);
      float coverage = clamp01(0.5f + (r - dist));
      blendCoverage(x, y, color, coverage);
    }
  }
}

void Canvas::fillRoundRect(int x, int y, int w, int h, int radius, uint32_t color) {
  if (w <= 0 || h <= 0) return;
  if (radius <= 0) {
    fillRect(x, y, w, h, color);
    return;
  }
  radius = std::min(radius, std::min(w, h) / 2);
  const float r = float(radius);
  const float cx = float(x) + float(w) * 0.5f;
  const float cy = float(y) + float(h) * 0.5f;
  const float hx = float(w) * 0.5f - r;
  const float hy = float(h) * 0.5f - r;
  const int x0 = std::max(clipX0_, x - 1);
  const int y0 = std::max(clipY0_, y - 1);
  const int x1 = std::min(clipX1_, x + w + 1);
  const int y1 = std::min(clipY1_, y + h + 1);
  for (int py = y0; py < y1; ++py) {
    float dy = std::fabs(float(py) + 0.5f - cy) - hy;
    if (dy < 0.0f) dy = 0.0f;
    for (int px = x0; px < x1; ++px) {
      float dx = std::fabs(float(px) + 0.5f - cx) - hx;
      if (dx < 0.0f) dx = 0.0f;
      float dist;
      if (dx == 0.0f && dy == 0.0f) {
        dist = -r;  // deep inside
      } else {
        dist = std::sqrt(dx * dx + dy * dy) - r;
      }
      float coverage = clamp01(0.5f - dist);
      blendCoverage(px, py, color, coverage);
    }
  }
}

void Canvas::strokeRect(int x, int y, int w, int h, uint32_t color, int thickness) {
  fillRect(x, y, w, thickness, color);
  fillRect(x, y + h - thickness, w, thickness, color);
  fillRect(x, y, thickness, h, color);
  fillRect(x + w - thickness, y, thickness, h, color);
}

void Canvas::line(int x0, int y0, int x1, int y1, uint32_t color, int thickness) {
  const float half = float(std::max(1, thickness)) * 0.5f;
  const int minX = std::max(clipX0_, std::min(x0, x1) - thickness - 1);
  const int maxX = std::min(clipX1_ - 1, std::max(x0, x1) + thickness + 1);
  const int minY = std::max(clipY0_, std::min(y0, y1) - thickness - 1);
  const int maxY = std::min(clipY1_ - 1, std::max(y0, y1) + thickness + 1);
  for (int y = minY; y <= maxY; ++y) {
    for (int x = minX; x <= maxX; ++x) {
      float d = distanceToSegment(float(x) + 0.5f, float(y) + 0.5f, float(x0) + 0.5f,
                                  float(y0) + 0.5f, float(x1) + 0.5f, float(y1) + 0.5f);
      float coverage = clamp01(0.5f + half - d);
      blendCoverage(x, y, color, coverage);
    }
  }
}

void Canvas::triangle(float x0, float y0, float x1, float y1, float x2, float y2,
                      uint32_t color) {
  const float pts[6] = {x0, y0, x1, y1, x2, y2};
  fillConvexPoly(pts, 3, color);
}

void Canvas::fillConvexPoly(const float* pts, int count, uint32_t color) {
  if (!pts || count < 3) return;
  float minX = pts[0], maxX = pts[0], minY = pts[1], maxY = pts[1];
  for (int i = 1; i < count; ++i) {
    minX = std::min(minX, pts[2 * i]);
    maxX = std::max(maxX, pts[2 * i]);
    minY = std::min(minY, pts[2 * i + 1]);
    maxY = std::max(maxY, pts[2 * i + 1]);
  }
  // Signed area to orient the edges so "inside" is positive.
  float area = 0.0f;
  for (int i = 0; i < count; ++i) {
    int j = (i + 1) % count;
    area += pts[2 * i] * pts[2 * j + 1] - pts[2 * j] * pts[2 * i + 1];
  }
  const float sign = area >= 0.0f ? 1.0f : -1.0f;

  int x0 = std::max(clipX0_, int(std::floor(minX)) - 1);
  int y0 = std::max(clipY0_, int(std::floor(minY)) - 1);
  int x1 = std::min(clipX1_ - 1, int(std::ceil(maxX)) + 1);
  int y1 = std::min(clipY1_ - 1, int(std::ceil(maxY)) + 1);
  if (x1 < x0 || y1 < y0) return;

  for (int y = y0; y <= y1; ++y) {
    float py = float(y) + 0.5f;
    for (int x = x0; x <= x1; ++x) {
      float px = float(x) + 0.5f;
      float coverage = 1.0f;
      for (int i = 0; i < count; ++i) {
        int j = (i + 1) % count;
        float ax = pts[2 * i], ay = pts[2 * i + 1];
        float bx = pts[2 * j], by = pts[2 * j + 1];
        float ex = bx - ax, ey = by - ay;
        float len = std::sqrt(ex * ex + ey * ey);
        if (len < 1e-6f) continue;
        // Cross product of (p - a) with (b - a); its sign depends on the
        // polygon winding, so flip it to make "inside" positive.
        float d = ((px - ax) * ey - (py - ay) * ex) / len;
        float inward = sign > 0.0f ? -d : d;
        float edgeCoverage = clamp01(0.5f + inward);
        coverage = std::min(coverage, edgeCoverage);
        if (coverage <= 0.0f) break;
      }
      if (coverage > 0.0f) blendCoverage(x, y, color, coverage);
    }
  }
}

int Canvas::textHeight(float scale) const {
  FontEngine& font = fontEngine();
  const int size = pixelSizeFor(scale);
  if (!font.ready) return size;
  int ascent = 0, descent = 0, lineGap = 0;
  stbtt_GetFontVMetrics(&font.info, &ascent, &descent, &lineGap);
  const float fs = stbtt_ScaleForPixelHeight(&font.info, float(size));
  return int(float(ascent - descent) * fs + 0.5f);
}

int Canvas::textWidth(const std::string& s, float scale) const {
  if (s.empty()) return 0;
  FontEngine& font = fontEngine();
  const int size = pixelSizeFor(scale);
  if (!font.ready) return int(float(s.size()) * float(size) * 0.5f + 0.5f);
  const float fs = stbtt_ScaleForPixelHeight(&font.info, float(size));
  float pen = 0.0f;
  int previous = 0;
  size_t i = 0;
  while (i < s.size()) {
    const int cp = nextCodepoint(s, i);
    if (previous)
      pen += float(stbtt_GetCodepointKernAdvance(&font.info, previous, cp)) * fs;
    int advance = 0, lsb = 0;
    stbtt_GetCodepointHMetrics(&font.info, cp, &advance, &lsb);
    pen += float(advance) * fs;
    previous = cp;
  }
  return int(pen + 0.5f);
}

void Canvas::text(int x, int y, const std::string& s, uint32_t color, float scale) {
  if (s.empty()) return;
  FontEngine& font = fontEngine();
  const int size = pixelSizeFor(scale);
  if (!font.ready) return;
  int ascent = 0, descent = 0, lineGap = 0;
  stbtt_GetFontVMetrics(&font.info, &ascent, &descent, &lineGap);
  const float fs = stbtt_ScaleForPixelHeight(&font.info, float(size));
  // `y` is the top of the text box.  The baseline is kept as a fractional
  // value: its phase is passed to the rasteriser so all glyphs share it.
  const float baselineF = float(y) + float(ascent) * fs;
  const int baseline = int(std::floor(baselineF));
  int subY = int((baselineF - float(baseline)) * 4.0f + 0.5f);
  if (subY >= 4) subY = 0;
  // Below ~17 px the original uses integer metrics: rounded origins keep the
  // stems crisp, and the phase is constant across the run.
  const bool integerMetrics = size <= 17;

  float pen = float(x);
  int previous = 0;
  size_t i = 0;
  while (i < s.size()) {
    const int cp = nextCodepoint(s, i);
    if (previous) pen += float(stbtt_GetCodepointKernAdvance(&font.info, previous, cp)) * fs;
    int cell = int(std::floor(pen));
    int subX = integerMetrics ? 0 : int((pen - float(cell)) * 4.0f + 0.5f);
    if (subX >= 4) {
      ++cell;
      subX = 0;
    }
    const Glyph& g = font.glyph(size, cp, subX, subY);
    if (g.w > 0 && g.h > 0) {
      const int gx = cell + g.xoff;
      const int gy = baseline + g.yoff;
      for (int row = 0; row < g.h; ++row) {
        const int py = gy + row;
        if (py < clipY0_ || py >= clipY1_) continue;
        const unsigned char* src = g.bitmap.data() + size_t(row) * size_t(g.w);
        for (int col = 0; col < g.w; ++col) {
          const unsigned char cov = src[col];
          if (!cov) continue;
          const int px = gx + col;
          if (px < clipX0_ || px >= clipX1_) continue;
          blendCoverage(px, py, color, float(cov) / 255.0f);
        }
      }
    }
    pen += g.advance;
    previous = cp;
  }
}

namespace {

// Rasterises `text` into an 8-bit coverage bitmap (0 = transparent).
bool textCoverage(const std::string& text, float scale, std::vector<unsigned char>& out, int& outW,
                  int& outH) {
  FontEngine& font = fontEngine();
  if (!font.ready || text.empty()) return false;
  const int size = pixelSizeFor(scale);
  int ascent = 0, descent = 0, lineGap = 0;
  stbtt_GetFontVMetrics(&font.info, &ascent, &descent, &lineGap);
  const float fs = stbtt_ScaleForPixelHeight(&font.info, float(size));
  const int baseline = int(float(ascent) * fs + 0.5f);
  const int height = int(float(ascent - descent) * fs + 0.5f) + 2;

  float pen = 0.0f;
  int previous = 0;
  size_t i = 0;
  while (i < text.size()) {
    const int cp = nextCodepoint(text, i);
    if (previous) pen += float(stbtt_GetCodepointKernAdvance(&font.info, previous, cp)) * fs;
    int advance = 0, lsb = 0;
    stbtt_GetCodepointHMetrics(&font.info, cp, &advance, &lsb);
    pen += float(advance) * fs;
    previous = cp;
  }
  outW = int(pen) + 4;
  outH = height;
  if (outW <= 0) return false;
  out.assign(size_t(outW) * size_t(outH), 0);

  float p = 2.0f;
  previous = 0;
  i = 0;
  while (i < text.size()) {
    const int cp = nextCodepoint(text, i);
    if (previous) p += float(stbtt_GetCodepointKernAdvance(&font.info, previous, cp)) * fs;
    const int cell = int(std::floor(p));
    const Glyph& g = font.glyph(size, cp, 0, 0);
    if (g.w > 0 && g.h > 0) {
      for (int row = 0; row < g.h; ++row) {
        const int y = baseline + 1 + g.yoff + row;
        if (y < 0 || y >= outH) continue;
        for (int col = 0; col < g.w; ++col) {
          const int x = cell + g.xoff + col;
          if (x < 0 || x >= outW) continue;
          const unsigned char cov = g.bitmap[size_t(row) * size_t(g.w) + size_t(col)];
          unsigned char& dst = out[size_t(y) * size_t(outW) + size_t(x)];
          dst = std::max(dst, cov);
        }
      }
    }
    p += g.advance;
    previous = cp;
  }
  return true;
}

}  // namespace

void Canvas::fillWatermark(int x, int y, int w, int h, const std::string& text,
                           uint32_t background, uint32_t foreground, float angleDeg,
                           float textScale, int cellW, int cellH) {
  if (w <= 0 || h <= 0) return;
  fillRect(x, y, w, h, background);
  std::vector<unsigned char> cov;
  int cw = 0, ch = 0;
  if (!textCoverage(text, textScale, cov, cw, ch)) return;
  if (cellW < cw + 20) cellW = cw + 20;
  if (cellH < ch + 12) cellH = ch + 12;

  const float angle = angleDeg * 3.14159265f / 180.0f;
  const float ca = std::cos(angle), sa = std::sin(angle);
  const int reach = int(std::sqrt(float(cw) * float(cw) + float(ch) * float(ch))) / 2 + 2;

  for (int cy = y - cellH; cy < y + h + cellH; cy += cellH) {
    const int rowIndex = (cy - (y - cellH)) / cellH;
    const int stagger = (rowIndex & 1) ? cellW / 2 : 0;
    for (int cx = x - cellW + stagger; cx < x + w + cellW; cx += cellW) {
      const int centreX = cx + cellW / 2;
      const int centreY = cy + cellH / 2;
      for (int dy = -reach; dy <= reach; ++dy) {
        const int py = centreY + dy;
        if (py < y || py >= y + h) continue;
        for (int dx = -reach; dx <= reach; ++dx) {
          const int px = centreX + dx;
          if (px < x || px >= x + w) continue;
          const float u = ca * float(dx) + sa * float(dy) + float(cw) * 0.5f;
          const float v = -sa * float(dx) + ca * float(dy) + float(ch) * 0.5f;
          const int su = int(u), sv = int(v);
          if (su < 0 || sv < 0 || su >= cw || sv >= ch) continue;
          const unsigned char c = cov[size_t(sv) * size_t(cw) + size_t(su)];
          if (!c) continue;
          blendCoverage(px, py, foreground, float(c) / 255.0f);
        }
      }
    }
  }
}

bool Canvas::savePng(const std::string& path) const {
  std::vector<unsigned char> rgba(size_t(width_) * size_t(height_) * 4);
  for (size_t i = 0; i < pixels_.size(); ++i) {
    const uint32_t p = pixels_[i];
    // Pixels are 0xAARRGGBB; PNG wants R,G,B,A bytes.
    rgba[i * 4 + 0] = static_cast<unsigned char>((p >> 16) & 0xff);
    rgba[i * 4 + 1] = static_cast<unsigned char>((p >> 8) & 0xff);
    rgba[i * 4 + 2] = static_cast<unsigned char>(p & 0xff);
    rgba[i * 4 + 3] = static_cast<unsigned char>((p >> 24) & 0xff);
  }
  return stbi_write_png(path.c_str(), width_, height_, 4, rgba.data(), width_ * 4) != 0;
}

void Canvas::drawRgb(const uint8_t* rgb, int sw, int sh, int dx, int dy) {
  if (!rgb) return;
  for (int y = 0; y < sh; ++y) {
    int ty = dy + y;
    if (ty < clipY0_ || ty >= clipY1_) continue;
    const uint8_t* row = rgb + size_t(y) * sw * 3;
    uint32_t* dstRow = pixels_.data() + size_t(ty) * size_t(width_);
    for (int x = 0; x < sw; ++x) {
      int tx = dx + x;
      if (tx < clipX0_ || tx >= clipX1_) continue;
      const uint8_t* p = row + size_t(x) * 3;
      dstRow[tx] = 0xff000000u | (uint32_t(p[0]) << 16) | (uint32_t(p[1]) << 8) | uint32_t(p[2]);
    }
  }
}

}  // namespace ui
