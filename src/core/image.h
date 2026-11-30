// Remote frame buffer: applies incoming JPEG tiles and renders/scales them.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "core/protocol.h"
#include "platform/platform.h"

namespace mpc {

class FrameBuffer {
 public:
  void resize(int width, int height);
  void clear();
  // Pixel format of the tiles, from the screen description's `code` byte:
  // 0x10 = 16-bit (RGB565), 0x18 = 24-bit RGB, 0x20 = 32-bit RGBA.
  void setPixelFormat(uint8_t code);
  bool valid() const;
  int width() const;
  int height() const;

  // Applies all tiles of an update.  Tiles that cannot be decoded, or that fall
  // entirely outside the image, are skipped like the original blitter does.
  bool apply(const Update& update, std::string& error);
  int lastSkippedTiles() const { return lastSkipped_; }
  int lastClippedTiles() const { return lastClipped_; }
  const std::string& lastSkipReason() const { return lastSkipReason_; }
  uint32_t lastKindMask() const { return lastKindMask_; }

  // Copies the current image as tightly packed RGB (3 bytes per pixel).
  void copyRgb(std::vector<uint8_t>& out) const;

  bool savePng(const std::string& path) const;

  // Scales `src` (sw*sh*3) into an ARGB canvas using aspect-fit (letterbox) or
  // 1:1 with an offset in pixels.  `canvas` is dw*dh pixels.
  static void drawFit(const uint8_t* src, int sw, int sh, uint32_t* canvas, int dw, int dh,
                      uint32_t background);
  static void drawActual(const uint8_t* src, int sw, int sh, uint32_t* canvas, int dw, int dh,
                         int offsetX, int offsetY, uint32_t background);

 private:
  mutable plat::Mutex mu_;
  int width_ = 0;
  int height_ = 0;
  std::vector<uint8_t> rgb_;
  int lastSkipped_ = 0;
  int lastClipped_ = 0;
  std::string lastSkipReason_;
  int bytesPerPixel_ = 3;
  uint32_t lastKindMask_ = 0;
};

// LZ4 block decompression (the original uses the "safe" decoder for kind 1
// tiles).  Returns the number of bytes produced, or -1 on malformed input.
int lz4DecodeBlock(const uint8_t* src, size_t srcLen, uint8_t* dst, size_t dstCapacity);

// Decodes one tile payload into raw pixels in the description's pixel format.
// kind 0 = raw, 1 = LZ4, 2 = JPEG, 3 = solid colour, 4 = 32-bit raw.
bool decodeTilePayload(const Tile& tile, int bytesPerPixel, std::vector<uint8_t>& pixels,
                       int& width, int& height, std::string* why = nullptr);

// Zstandard decompression, loaded at run time (libzstd.so / zstd.dll).
bool zstdAvailable();
bool zstdDecompress(const uint8_t* src, size_t srcLen, std::vector<uint8_t>& out,
                    size_t expectedSize);

// Standalone JPEG helpers (used by tests and the recorder).
bool decodeJpeg(const uint8_t* data, size_t size, std::vector<uint8_t>& rgb, int& width,
                int& height);
bool encodeJpeg(const uint8_t* rgb, int width, int height, int quality,
                std::vector<uint8_t>& out);

}  // namespace mpc
