#include "core/image.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include <zstd.h>

#include "stb/stb_image.h"
#include "stb/stb_image_write.h"

namespace mpc {
namespace {

void jpegWrite(void* context, void* data, int size) {
  auto* out = static_cast<std::vector<uint8_t>*>(context);
  const uint8_t* p = static_cast<const uint8_t*>(data);
  out->insert(out->end(), p, p + size);
}

inline uint32_t pack(uint8_t r, uint8_t g, uint8_t b) {
  return 0xff000000u | (uint32_t(r) << 16) | (uint32_t(g) << 8) | uint32_t(b);
}

}  // namespace

bool zstdAvailable() { return true; }

bool zstdDecompress(const uint8_t* src, size_t srcLen, std::vector<uint8_t>& out,
                    size_t expectedSize) {
  unsigned long long declared = ZSTD_getFrameContentSize(src, srcLen);
  size_t capacity = expectedSize;
  if (declared != ZSTD_CONTENTSIZE_UNKNOWN && declared != ZSTD_CONTENTSIZE_ERROR)
    capacity = size_t(declared);
  if (capacity == 0) return false;
  out.resize(capacity);
  size_t n = ZSTD_decompress(out.data(), out.size(), src, srcLen);
  if (ZSTD_isError(n) || n != capacity) {
    out.clear();
    return false;
  }
  return true;
}

bool decodeJpeg(const uint8_t* data, size_t size, std::vector<uint8_t>& rgb, int& width,
                int& height) {
  int comp = 0;
  stbi_uc* pixels = stbi_load_from_memory(data, int(size), &width, &height, &comp, 3);
  if (!pixels) {
    // Some tiles carry a small prefix (length or alignment bytes) before the
    // SOI marker: retry from the first FF D8 found near the start.
    for (size_t skip = 1; skip < 64 && skip + 4 < size; ++skip) {
      if (data[skip] == 0xff && data[skip + 1] == 0xd8) {
        pixels = stbi_load_from_memory(data + skip, int(size - skip), &width, &height, &comp, 3);
        break;
      }
    }
  }
  if (!pixels) return false;
  rgb.assign(pixels, pixels + size_t(width) * size_t(height) * 3);
  stbi_image_free(pixels);
  return true;
}

bool encodeJpeg(const uint8_t* rgb, int width, int height, int quality,
                std::vector<uint8_t>& out) {
  out.clear();
  return stbi_write_jpg_to_func(jpegWrite, &out, width, height, 3, rgb, quality) != 0;
}

void FrameBuffer::setPixelFormat(uint8_t code) {
  plat::LockGuard lock(mu_);
  switch (code) {
    case 0x10: bytesPerPixel_ = 2; break;  // RGB565
    case 0x20: bytesPerPixel_ = 4; break;  // RGBA
    default: bytesPerPixel_ = 3; break;    // 0x18 and anything unknown: RGB888
  }
}

int lz4DecodeBlock(const uint8_t* src, size_t srcLen, uint8_t* dst, size_t dstCapacity) {
  const uint8_t* ip = src;
  const uint8_t* iend = src + srcLen;
  uint8_t* op = dst;
  uint8_t* oend = dst + dstCapacity;
  while (ip < iend) {
    uint8_t token = *ip++;
    size_t literals = token >> 4;
    if (literals == 15) {
      uint8_t b;
      do {
        if (ip >= iend) return -1;
        b = *ip++;
        literals += b;
      } while (b == 255);
    }
    if (literals) {
      if (size_t(iend - ip) < literals || size_t(oend - op) < literals) return -1;
      std::memcpy(op, ip, literals);
      ip += literals;
      op += literals;
    }
    if (ip == iend) break;  // last sequence ends with literals
    if (iend - ip < 2) return -1;
    size_t offset = size_t(ip[0]) | (size_t(ip[1]) << 8);
    ip += 2;
    if (offset == 0 || offset > size_t(op - dst)) return -1;
    size_t match = token & 15;
    if (match == 15) {
      uint8_t b;
      do {
        if (ip >= iend) return -1;
        b = *ip++;
        match += b;
      } while (b == 255);
    }
    match += 4;
    if (size_t(oend - op) < match) return -1;
    const uint8_t* mp = op - offset;
    for (size_t i = 0; i < match; ++i) op[i] = mp[i];  // byte-wise: handles overlap
    op += match;
  }
  return int(op - dst);
}

bool decodeTilePayload(const Tile& tile, int bytesPerPixel, std::vector<uint8_t>& pixels,
                       int& width, int& height, std::string* why) {
  pixels.clear();
  width = tile.w;
  height = tile.h;
  if (tile.w == 0 || tile.h == 0) {
    if (why) *why = "empty tile";
    return false;
  }
  if (bytesPerPixel < 2 || bytesPerPixel > 4) bytesPerPixel = 3;
  const size_t expected = size_t(tile.w) * size_t(tile.h) * size_t(bytesPerPixel);
  const uint8_t* data = tile.payload.data();
  const size_t len = tile.payload.size();

  switch (tile.kind) {
    case 0:  // raw pixels, exact size
      if (len != expected) {
        if (why) *why = "raw size";
        return false;
      }
      pixels.assign(data, data + expected);
      return true;
    case 1: {  // LZ4 block
      pixels.resize(expected);
      int n = lz4DecodeBlock(data, len, pixels.data(), expected);
      if (n < 0 || size_t(n) != expected) {
        if (why) *why = "lz4 size";
        pixels.clear();
        return false;
      }
      return true;
    }
    case 2: {  // JPEG, possibly wrapped in a Zstandard frame
      std::vector<uint8_t> inflated;
      const uint8_t* jpegData = data;
      size_t jpegLen = len;
      if (len > 4 && data[0] == 0x28 && data[1] == 0xb5 && data[2] == 0x2f && data[3] == 0xfd) {
        if (!zstdDecompress(data, len, inflated, expected)) {
          if (why) *why = "zstd";
          return false;
        }
        // The frame holds raw pixels or a JPEG.
        if (inflated.size() == expected) {
          pixels = inflated;
          return true;
        }
        jpegData = inflated.data();
        jpegLen = inflated.size();
      }
      int dw = 0, dh = 0;
      std::vector<uint8_t> rgb;
      if (!decodeJpeg(jpegData, jpegLen, rgb, dw, dh)) {
        if (why) {
          char buf[64];
          std::snprintf(buf, sizeof(buf), "jpeg %02x%02x%02x%02x len=%zu",
                        jpegLen > 0 ? jpegData[0] : 0, jpegLen > 1 ? jpegData[1] : 0,
                        jpegLen > 2 ? jpegData[2] : 0, jpegLen > 3 ? jpegData[3] : 0, jpegLen);
          *why = buf;
        }
        return false;
      }
      // The original decodes into the description's pixel format: an RGBA
      // image gets alpha 255, an RGB565 image is packed, RGB stays as is.
      const size_t n = size_t(dw) * size_t(dh);
      pixels.resize(n * size_t(bytesPerPixel));
      for (size_t i = 0; i < n; ++i) {
        const uint8_t r = rgb[i * 3], g = rgb[i * 3 + 1], b = rgb[i * 3 + 2];
        if (bytesPerPixel == 4) {
          // 32-bit tiles are BGRA on the wire; keep that order here so raw,
          // LZ4 and JPEG tiles all reach the blitter in the same layout.
          pixels[i * 4] = b;
          pixels[i * 4 + 1] = g;
          pixels[i * 4 + 2] = r;
          pixels[i * 4 + 3] = 255;
        } else if (bytesPerPixel == 2) {
          uint16_t v = uint16_t(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
          pixels[i * 2] = uint8_t(v & 0xff);
          pixels[i * 2 + 1] = uint8_t(v >> 8);
        } else {
          pixels[i * 3] = r;
          pixels[i * 3 + 1] = g;
          pixels[i * 3 + 2] = b;
        }
      }
      width = dw;
      height = dh;
      return true;
    }
    case 3: {  // solid colour: payload is one pixel
      if (len != size_t(bytesPerPixel)) {
        if (why) *why = "solid size";
        return false;
      }
      pixels.resize(expected);
      for (size_t i = 0; i < size_t(tile.w) * size_t(tile.h); ++i) {
        std::memcpy(&pixels[i * size_t(bytesPerPixel)], data, size_t(bytesPerPixel));
      }
      return true;
    }
    case 4: {  // 32-bit pixels
      if (bytesPerPixel != 4 || len != expected) {
        if (why) *why = "rgba size";
        return false;
      }
      pixels.assign(data, data + expected);
      return true;
    }
    default:
      if (why) *why = "kind";
      return false;
  }
}

void FrameBuffer::resize(int width, int height) {
  plat::LockGuard lock(mu_);
  width_ = width;
  height_ = height;
  rgb_.assign(size_t(width) * size_t(height) * 3, 0);
}

void FrameBuffer::clear() {
  plat::LockGuard lock(mu_);
  std::fill(rgb_.begin(), rgb_.end(), uint8_t(0));
}

bool FrameBuffer::valid() const {
  plat::LockGuard lock(mu_);
  return width_ > 0 && height_ > 0;
}

int FrameBuffer::width() const {
  plat::LockGuard lock(mu_);
  return width_;
}

int FrameBuffer::height() const {
  plat::LockGuard lock(mu_);
  return height_;
}

bool FrameBuffer::apply(const Update& update, std::string& error) {
  plat::LockGuard lock(mu_);
  error.clear();
  lastSkipped_ = 0;
  lastClipped_ = 0;
  lastSkipReason_.clear();
  lastKindMask_ = 0;
  if (width_ <= 0 || height_ <= 0) {
    error = "no screen description";
    return false;
  }
  for (const Tile& t : update.tiles) {
    if (t.kind < 32) lastKindMask_ |= (1u << t.kind);
    if (t.w == 0 || t.h == 0) continue;
    std::vector<uint8_t> pixels;
    int pw = 0, ph = 0;
    std::string why;
    if (!decodeTilePayload(t, bytesPerPixel_, pixels, pw, ph, &why)) {
      // The original skips tiles it cannot decode instead of dropping the link.
      ++lastSkipped_;
      lastSkipReason_ = "kind " + std::to_string(int(t.kind)) + " at " +
                        std::to_string(t.x) + "," + std::to_string(t.y) + " " +
                        std::to_string(t.w) + "x" + std::to_string(t.h) + ": " + why;
      continue;
    }
    int w = std::min<int>(t.w, pw);
    int h = std::min<int>(t.h, ph);
    if (t.x >= width_ || t.y >= height_) {
      ++lastClipped_;
      continue;
    }
    if (t.x + w > width_) w = width_ - t.x;
    if (t.y + h > height_) h = height_ - t.y;
    if (w <= 0 || h <= 0) {
      ++lastClipped_;
      continue;
    }
    for (int y = 0; y < h; ++y) {
      uint8_t* dst = &rgb_[(size_t(t.y + y) * size_t(width_) + t.x) * 3];
      const uint8_t* src = &pixels[size_t(y) * size_t(pw) * size_t(bytesPerPixel_)];
      for (int x = 0; x < w; ++x) {
        const uint8_t* p = src + size_t(x) * size_t(bytesPerPixel_);
        if (bytesPerPixel_ == 2) {
          uint16_t v = uint16_t(p[0] | (p[1] << 8));
          dst[3 * x + 0] = uint8_t(((v >> 11) & 0x1f) * 255 / 31);
          dst[3 * x + 1] = uint8_t(((v >> 5) & 0x3f) * 255 / 63);
          dst[3 * x + 2] = uint8_t((v & 0x1f) * 255 / 31);
        } else if (bytesPerPixel_ == 4) {
          // The device sends 32-bit pixels as B,G,R,A (Windows DIB order).
          dst[3 * x + 0] = p[2];
          dst[3 * x + 1] = p[1];
          dst[3 * x + 2] = p[0];
        } else {
          dst[3 * x + 0] = p[0];
          dst[3 * x + 1] = p[1];
          dst[3 * x + 2] = p[2];
        }
      }
    }
  }
  return true;
}

void FrameBuffer::copyRgb(std::vector<uint8_t>& out) const {
  plat::LockGuard lock(mu_);
  out = rgb_;
}

bool FrameBuffer::savePng(const std::string& path) const {
  plat::LockGuard lock(mu_);
  if (width_ <= 0 || height_ <= 0) return false;
  return stbi_write_png(path.c_str(), width_, height_, 3, rgb_.data(),
                        width_ * 3) != 0;
}

void FrameBuffer::drawFit(const uint8_t* src, int sw, int sh, uint32_t* canvas, int dw, int dh,
                          uint32_t background) {
  for (int i = 0; i < dw * dh; ++i) canvas[i] = background;
  if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
  double scale = std::min(double(dw) / sw, double(dh) / sh);
  int tw = std::max(1, int(sw * scale));
  int th = std::max(1, int(sh * scale));
  int ox = (dw - tw) / 2;
  int oy = (dh - th) / 2;

  // Heavy downscaling: average source pixels per destination pixel instead of
  // point-sampling a bilinear kernel, which would alias thin screen details.
  if (scale < 0.75) {
    for (int y = 0; y < th; ++y) {
      int y0 = int(int64_t(y) * sh / th);
      int y1 = std::max(y0 + 1, int(int64_t(y + 1) * sh / th));
      if (y1 > sh) y1 = sh;
      uint32_t* row = canvas + size_t(oy + y) * dw + ox;
      for (int x = 0; x < tw; ++x) {
        int x0 = int(int64_t(x) * sw / tw);
        int x1 = std::max(x0 + 1, int(int64_t(x + 1) * sw / tw));
        if (x1 > sw) x1 = sw;
        uint32_t sum[3] = {0, 0, 0};
        uint32_t count = 0;
        for (int sy = y0; sy < y1; ++sy) {
          const uint8_t* srcRow = src + size_t(sy) * sw * 3;
          for (int sx = x0; sx < x1; ++sx) {
            const uint8_t* p = srcRow + size_t(sx) * 3;
            sum[0] += p[0];
            sum[1] += p[1];
            sum[2] += p[2];
            ++count;
          }
        }
        if (count == 0) count = 1;
        row[x] = pack(uint8_t(sum[0] / count), uint8_t(sum[1] / count),
                      uint8_t(sum[2] / count));
      }
    }
    return;
  }

  for (int y = 0; y < th; ++y) {
    double sy = (y + 0.5) * sh / th - 0.5;
    int y0 = int(sy);
    double fy = sy - y0;
    int y1 = std::min(sh - 1, std::max(0, y0 + 1));
    y0 = std::min(sh - 1, std::max(0, y0));
    uint32_t* row = canvas + size_t(oy + y) * dw + ox;
    for (int x = 0; x < tw; ++x) {
      double sx = (x + 0.5) * sw / tw - 0.5;
      int x0 = int(sx);
      double fx = sx - x0;
      int x1 = std::min(sw - 1, std::max(0, x0 + 1));
      x0 = std::min(sw - 1, std::max(0, x0));
      const uint8_t* p00 = src + (size_t(y0) * sw + x0) * 3;
      const uint8_t* p10 = src + (size_t(y0) * sw + x1) * 3;
      const uint8_t* p01 = src + (size_t(y1) * sw + x0) * 3;
      const uint8_t* p11 = src + (size_t(y1) * sw + x1) * 3;
      uint8_t c[3];
      for (int k = 0; k < 3; ++k) {
        double v = (1 - fy) * ((1 - fx) * p00[k] + fx * p10[k]) +
                   fy * ((1 - fx) * p01[k] + fx * p11[k]);
        c[k] = uint8_t(std::min(255.0, std::max(0.0, v + 0.5)));
      }
      row[x] = pack(c[0], c[1], c[2]);
    }
  }
}

void FrameBuffer::drawActual(const uint8_t* src, int sw, int sh, uint32_t* canvas, int dw,
                             int dh, int offsetX, int offsetY, uint32_t background) {
  for (int i = 0; i < dw * dh; ++i) canvas[i] = background;
  if (sw <= 0 || sh <= 0) return;
  for (int y = 0; y < dh; ++y) {
    int sy = y - offsetY;
    if (sy < 0 || sy >= sh) continue;
    uint32_t* row = canvas + size_t(y) * dw;
    const uint8_t* srcRow = src + size_t(sy) * sw * 3;
    for (int x = 0; x < dw; ++x) {
      int sx = x - offsetX;
      if (sx < 0 || sx >= sw) continue;
      const uint8_t* p = srcRow + size_t(sx) * 3;
      row[x] = pack(p[0], p[1], p[2]);
    }
  }
}

}  // namespace mpc
