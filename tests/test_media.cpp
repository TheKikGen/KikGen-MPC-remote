#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "core/image.h"
#include "core/mov_recorder.h"
#include "test_util.h"

using namespace mpc;

namespace {

std::vector<uint8_t> gradient(int w, int h) {
  std::vector<uint8_t> rgb(size_t(w) * h * 3);
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      uint8_t* p = &rgb[(size_t(y) * w + x) * 3];
      p[0] = uint8_t(x * 255 / (w - 1));
      p[1] = uint8_t(y * 255 / (h - 1));
      p[2] = 80;
    }
  }
  return rgb;
}

Update singleTile(int x, int y, int w, int h, const std::vector<uint8_t>& rgb, int tw, int th) {
  Update u;
  u.seq = 1;
  u.frame = 1;
  Tile t;
  t.x = uint16_t(x);
  t.y = uint16_t(y);
  t.w = uint16_t(w);
  t.h = uint16_t(h);
  t.kind = 2;  // JPEG tile
  CHECK(encodeJpeg(rgb.data(), tw, th, 92, t.payload));
  u.tiles.push_back(std::move(t));
  u.valid = true;
  return u;
}

}  // namespace

TEST(jpeg_roundtrip_keeps_dimensions) {
  std::vector<uint8_t> src = gradient(64, 48);
  std::vector<uint8_t> jpeg;
  CHECK(encodeJpeg(src.data(), 64, 48, 90, jpeg));
  CHECK(jpeg.size() > 100);
  CHECK_EQ(int(jpeg[0]), 0xff);
  CHECK_EQ(int(jpeg[1]), 0xd8);

  std::vector<uint8_t> back;
  int w = 0, h = 0;
  CHECK(decodeJpeg(jpeg.data(), jpeg.size(), back, w, h));
  CHECK_EQ(w, 64);
  CHECK_EQ(h, 48);
  double err = 0;
  for (size_t i = 0; i < back.size(); ++i) err += std::abs(int(back[i]) - int(src[i]));
  err /= double(back.size());
  CHECK(err < 8.0);
}

TEST(frame_buffer_applies_tiles_and_clips) {
  FrameBuffer fb;
  fb.resize(64, 48);
  std::vector<uint8_t> red(size_t(32) * 24 * 3, 0);
  for (size_t i = 0; i < red.size(); i += 3) red[i] = 255;
  Update u = singleTile(10, 8, 32, 24, red, 32, 24);
  std::string err;
  CHECK(fb.apply(u, err));
  std::vector<uint8_t> rgb;
  fb.copyRgb(rgb);
  const uint8_t* inside = &rgb[(size_t(12) * 64 + 14) * 3];
  CHECK(inside[0] > 200);
  const uint8_t* outside = &rgb[(size_t(2) * 64 + 2) * 3];
  CHECK_EQ(int(outside[0]), 0);

  // A tile that runs off the frame is clipped, not rejected.
  Update clipped = singleTile(60, 40, 32, 32, red, 32, 32);
  CHECK(fb.apply(clipped, err));
  fb.copyRgb(rgb);
  CHECK(rgb[(size_t(46) * 64 + 62) * 3] > 200);
}

TEST(lz4_block_decoder) {
  // Literal-only sequence: token 0x80 = 8 literals, no match.
  const uint8_t literals[] = {0x80, 'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h'};
  uint8_t out[32] = {0};
  CHECK_EQ(lz4DecodeBlock(literals, sizeof(literals), out, sizeof(out)), 8);
  CHECK(std::memcmp(out, "abcdefgh", 8) == 0);

  // "abc" + match(offset 3, length 6) => "abcabcabc"
  const uint8_t match[] = {0x32, 'a', 'b', 'c', 0x03, 0x00};
  CHECK_EQ(lz4DecodeBlock(match, sizeof(match), out, sizeof(out)), 9);
  CHECK(std::memcmp(out, "abcabcabc", 9) == 0);

  // Long literal run: token 0xF0, extension 5 -> 20 literals.
  uint8_t longRun[2 + 20];
  longRun[0] = 0xF0;
  longRun[1] = 5;
  for (int i = 0; i < 20; ++i) longRun[2 + i] = uint8_t('A' + i % 26);
  CHECK_EQ(lz4DecodeBlock(longRun, sizeof(longRun), out, sizeof(out)), 20);

  // Truncated input and bad offset are rejected.
  CHECK(lz4DecodeBlock(literals, 3, out, sizeof(out)) < 0);
  const uint8_t badOffset[] = {0x10, 'a', 0x00, 0x00};
  CHECK(lz4DecodeBlock(badOffset, sizeof(badOffset), out, sizeof(out)) < 0);
  // Output too small.
  CHECK(lz4DecodeBlock(literals, sizeof(literals), out, 4) < 0);
}

TEST(tile_kinds_decode) {
  std::vector<uint8_t> pixels;
  int w = 0, h = 0;
  std::string why;

  // kind 0: raw RGB888
  Tile raw;
  raw.w = 2;
  raw.h = 1;
  raw.kind = 0;
  raw.payload = {1, 2, 3, 4, 5, 6};
  CHECK(decodeTilePayload(raw, 3, pixels, w, h, &why));
  CHECK_EQ(pixels.size(), size_t(6));
  CHECK_EQ(int(pixels[5]), 6);

  // kind 1: LZ4 literal-only
  Tile lz;
  lz.w = 1;
  lz.h = 1;
  lz.kind = 1;
  lz.payload = {0x30, 9, 8, 7};
  CHECK(decodeTilePayload(lz, 3, pixels, w, h, &why));
  CHECK_EQ(int(pixels[0]), 9);

  // kind 3: solid colour
  Tile solid;
  solid.w = 2;
  solid.h = 2;
  solid.kind = 3;
  solid.payload = {11, 22, 33};
  CHECK(decodeTilePayload(solid, 3, pixels, w, h, &why));
  CHECK_EQ(pixels.size(), size_t(12));
  CHECK_EQ(int(pixels[10]), 22);

  // kind 4: 32-bit pixels
  Tile rgba;
  rgba.w = 1;
  rgba.h = 1;
  rgba.kind = 4;
  rgba.payload = {10, 20, 30, 255};
  CHECK(decodeTilePayload(rgba, 4, pixels, w, h, &why));
  CHECK_EQ(int(pixels[2]), 30);

  // Wrong payload sizes are rejected.
  Tile bad = raw;
  bad.payload.pop_back();
  CHECK(!decodeTilePayload(bad, 3, pixels, w, h, &why));
  Tile badSolid = solid;
  badSolid.payload = {1};
  CHECK(!decodeTilePayload(badSolid, 3, pixels, w, h, &why));
}

TEST(frame_buffer_converts_pixel_formats) {
  // RGB565: pure red is 0xF800.
  FrameBuffer fb;
  fb.setPixelFormat(0x10);
  fb.resize(1, 1);
  Update u;
  Tile t;
  t.w = 1;
  t.h = 1;
  t.kind = 0;
  t.payload = {0x00, 0xF8};
  u.tiles.push_back(t);
  std::string err;
  CHECK(fb.apply(u, err));
  std::vector<uint8_t> rgb;
  fb.copyRgb(rgb);
  CHECK(rgb[0] > 240 && rgb[1] < 10 && rgb[2] < 10);

  // 32-bit tiles are BGRA on the wire: the alpha is ignored and the two colour
  // channels are swapped back to RGB for display.
  FrameBuffer fb2;
  fb2.setPixelFormat(0x20);
  fb2.resize(1, 1);
  Tile t2;
  t2.w = 1;
  t2.h = 1;
  t2.kind = 4;
  t2.payload = {10, 20, 30, 255};  // B=10, G=20, R=30
  Update u2;
  u2.tiles.push_back(t2);
  CHECK(fb2.apply(u2, err));
  fb2.copyRgb(rgb);
  CHECK_EQ(int(rgb[0]), 30);
  CHECK_EQ(int(rgb[1]), 20);
  CHECK_EQ(int(rgb[2]), 10);
}

TEST(frame_buffer_reads_32bit_tiles_as_bgra) {
  // A saturated blue pixel in BGRA must come out blue, and a saturated red one
  // red; this is the regression that made the remote picture look colour-swapped.
  FrameBuffer fb;
  fb.setPixelFormat(0x20);
  fb.resize(2, 1);
  Tile t;
  t.x = 0;
  t.y = 0;
  t.w = 2;
  t.h = 1;
  t.kind = 0;  // raw
  t.payload = {255, 0, 0, 255,    // blue
               0, 0, 255, 255};  // red
  Update u;
  u.tiles.push_back(t);
  std::string err;
  CHECK(fb.apply(u, err));
  std::vector<uint8_t> rgb;
  fb.copyRgb(rgb);
  CHECK_EQ(int(rgb[0]), 0);
  CHECK_EQ(int(rgb[1]), 0);
  CHECK_EQ(int(rgb[2]), 255);
  CHECK_EQ(int(rgb[3]), 255);
  CHECK_EQ(int(rgb[4]), 0);
  CHECK_EQ(int(rgb[5]), 0);
}

TEST(frame_buffer_skips_bad_tiles) {
  FrameBuffer fb;
  fb.resize(8, 8);
  std::vector<uint8_t> red(size_t(8) * 8 * 3, 0);
  for (size_t i = 0; i < red.size(); i += 3) red[i] = 255;
  std::string err;
  CHECK(fb.apply(singleTile(0, 0, 8, 8, red, 8, 8), err));

  // A tile that is not a decodable image is skipped, the frame stays valid.
  Update u;
  Tile bad;
  bad.x = 0;
  bad.y = 0;
  bad.w = 8;
  bad.h = 8;
  bad.payload = {1, 2, 3, 4};
  u.tiles.push_back(bad);
  CHECK(fb.apply(u, err));
  CHECK_EQ(fb.lastSkippedTiles(), 1);
  std::vector<uint8_t> rgb;
  fb.copyRgb(rgb);
  CHECK(rgb[0] > 200);  // previous content preserved

  // A tile entirely outside the frame is skipped as well.
  Update outside = singleTile(200, 200, 8, 8, red, 8, 8);
  CHECK(fb.apply(outside, err));
}

TEST(png_file_is_valid) {
  FrameBuffer fb;
  fb.resize(40, 30);
  std::string err;
  std::vector<uint8_t> rgb = gradient(40, 30);
  fb.apply(singleTile(0, 0, 40, 30, rgb, 40, 30), err);
  CHECK(fb.savePng("/tmp/mpc_frame_test.png"));
  FILE* f = std::fopen("/tmp/mpc_frame_test.png", "rb");
  CHECK(f != nullptr);
  unsigned char head[33] = {0};
  size_t n = std::fread(head, 1, sizeof(head), f);
  std::fclose(f);
  CHECK(n == sizeof(head));
  CHECK_EQ(int(head[0]), 0x89);
  CHECK_EQ(int(head[1]), 'P');
  // IHDR width/height are big-endian at offsets 16..23.
  uint32_t w = (uint32_t(head[16]) << 24) | (uint32_t(head[17]) << 16) |
               (uint32_t(head[18]) << 8) | head[19];
  uint32_t h = (uint32_t(head[20]) << 24) | (uint32_t(head[21]) << 16) |
               (uint32_t(head[22]) << 8) | head[23];
  CHECK_EQ(w, 40u);
  CHECK_EQ(h, 30u);
  std::remove("/tmp/mpc_frame_test.png");
}

TEST(scaling_modes) {
  std::vector<uint8_t> src = gradient(64, 32);
  std::vector<uint32_t> canvas(100 * 100);
  FrameBuffer::drawFit(src.data(), 64, 32, canvas.data(), 100, 100, 0xff202020);
  CHECK_EQ(canvas[0], 0xff202020u);           // letterbox top-left
  CHECK_EQ(canvas[99 * 100 + 99], 0xff202020u);
  CHECK(canvas[50 * 100 + 50] != 0xff202020u);  // picture in the middle

  FrameBuffer::drawActual(src.data(), 64, 32, canvas.data(), 100, 100, 10, 5, 0xff000000);
  CHECK_EQ(canvas[0], 0xff000000u);  // first rows are outside the 1:1 picture
  CHECK(canvas[6 * 100 + 11] != 0xff000000u);
}

TEST(mov_recorder_writes_expected_atoms) {
  MovRecorder rec;
  std::string err;
  CHECK(rec.open("/tmp/mpc_test.mov", 64, 48, 10, err));
  CHECK(rec.setAudioFormat(48000, 2));
  std::vector<uint8_t> frame = gradient(64, 48);
  std::vector<int16_t> audio(size_t(960) * 2);
  for (size_t i = 0; i < audio.size(); ++i) audio[i] = int16_t((i * 97) % 2000 - 1000);
  for (int i = 0; i < 8; ++i) {
    frame[(size_t(i) * 3) % frame.size()] ^= 0xff;
    rec.addFrame(frame.data(), 85);
    rec.addAudio(audio.data(), 960);
  }
  CHECK_EQ(int(rec.frameCount()), 8);
  CHECK(rec.close());

  FILE* f = std::fopen("/tmp/mpc_test.mov", "rb");
  CHECK(f != nullptr);
  std::string all;
  char buf[4096];
  size_t n;
  while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) all.append(buf, n);
  std::fclose(f);
  CHECK(all.size() > 2000);
  CHECK(all.compare(4, 4, "ftyp") == 0);
  CHECK(all.find("mdat") != std::string::npos);
  CHECK(all.find("moov") != std::string::npos);
  CHECK(all.find("trak") != std::string::npos);
  CHECK(all.find("jpeg") != std::string::npos);
  CHECK(all.find("sowt") != std::string::npos);
  CHECK(all.find("stco") == std::string::npos);
  CHECK(all.find("co64") != std::string::npos);
  std::remove("/tmp/mpc_test.mov");
}

TEST(mov_recorder_requires_frames) {
  MovRecorder rec;
  std::string err;
  CHECK(rec.open("/tmp/mpc_empty.mov", 16, 16, 30, err));
  CHECK(!rec.close());  // no frames recorded
  std::remove("/tmp/mpc_empty.mov");
}

TEST_MAIN()
