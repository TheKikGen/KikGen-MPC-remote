#include "core/mov_recorder.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

#include "core/image.h"

namespace mpc {
namespace {

struct Box {
  std::vector<uint8_t> b;

  size_t begin(const char* type) {
    size_t off = b.size();
    u32(0);
    for (int i = 0; i < 4; ++i) b.push_back(uint8_t(type[i]));
    return off;
  }
  size_t beginFull(const char* type, uint8_t version, uint32_t flags) {
    size_t off = begin(type);
    b.push_back(version);
    b.push_back(uint8_t(flags >> 16));
    b.push_back(uint8_t(flags >> 8));
    b.push_back(uint8_t(flags));
    return off;
  }
  void end(size_t off) {
    uint32_t size = uint32_t(b.size() - off);
    b[off] = uint8_t(size >> 24);
    b[off + 1] = uint8_t(size >> 16);
    b[off + 2] = uint8_t(size >> 8);
    b[off + 3] = uint8_t(size);
  }
  void u8(uint8_t v) { b.push_back(v); }
  void u16(uint16_t v) {
    b.push_back(uint8_t(v >> 8));
    b.push_back(uint8_t(v));
  }
  void u32(uint32_t v) {
    b.push_back(uint8_t(v >> 24));
    b.push_back(uint8_t(v >> 16));
    b.push_back(uint8_t(v >> 8));
    b.push_back(uint8_t(v));
  }
  void u64(uint64_t v) {
    u32(uint32_t(v >> 32));
    u32(uint32_t(v));
  }
  void zero(size_t n) { b.insert(b.end(), n, uint8_t(0)); }
  void str(const char* s) {
    size_t n = std::strlen(s);
    b.insert(b.end(), s, s + n);
  }
  void matrix() {
    u32(0x00010000);
    u32(0);
    u32(0);
    u32(0);
    u32(0x00010000);
    u32(0);
    u32(0);
    u32(0);
    u32(0x40000000);
  }
};

bool writeAll(FILE* f, const void* data, size_t size) {
  return std::fwrite(data, 1, size, f) == size;
}

}  // namespace

struct MovRecorder::Impl {
  FILE* file = nullptr;
  std::string path;
  int width = 0;
  int height = 0;
  int fps = 30;
  long long mdatStart = 0;
  uint64_t dataBytes = 0;

  uint32_t videoFrames = 0;
  std::vector<uint32_t> videoSizes;
  std::vector<uint64_t> videoOffsets;

  bool audioConfigured = false;
  uint32_t audioRate = 0;
  uint8_t audioChannels = 0;
  uint32_t audioSamples = 0;
  std::vector<uint32_t> audioChunkSamples;
  std::vector<uint64_t> audioOffsets;

  bool writeBox(const Box& box) {
    return file && writeAll(file, box.b.data(), box.b.size());
  }
  void writeTrack(Box& moov, uint32_t trackId, bool audio, uint32_t mediaTimescale,
                  uint64_t mediaDuration, uint32_t movieDurationMs);
  void writeVideoSampleEntry(Box& stsd);
  void writeAudioSampleEntry(Box& stsd);
};

void MovRecorder::Impl::writeVideoSampleEntry(Box& stsd) {
  size_t e = stsd.begin("jpeg");
  stsd.zero(6);
  stsd.u16(1);  // data reference index
  stsd.u16(0);  // version
  stsd.u16(0);  // revision
  stsd.u32(0);  // vendor
  stsd.u32(0);  // temporal quality
  stsd.u32(0);  // spatial quality
  stsd.u16(uint16_t(width));
  stsd.u16(uint16_t(height));
  stsd.u32(0x00480000);  // 72 dpi
  stsd.u32(0x00480000);
  stsd.u32(0);  // data size
  stsd.u16(1);  // frame count
  const char* name = "Photo - JPEG";
  size_t n = std::strlen(name);
  stsd.u8(uint8_t(n));
  stsd.b.insert(stsd.b.end(), name, name + n);
  stsd.zero(31 - n);
  stsd.u16(24);  // depth
  stsd.u16(0xffff);
  stsd.end(e);
}

void MovRecorder::Impl::writeAudioSampleEntry(Box& stsd) {
  size_t e = stsd.begin("sowt");
  stsd.zero(6);
  stsd.u16(1);
  stsd.u16(0);
  stsd.u16(0);
  stsd.u32(0);
  stsd.u16(audioChannels);
  stsd.u16(16);
  stsd.u16(0);
  stsd.u16(0);
  stsd.u32(audioRate << 16);
  stsd.end(e);
}

void MovRecorder::Impl::writeTrack(Box& moov, uint32_t trackId, bool audio,
                                   uint32_t mediaTimescale, uint64_t mediaDuration,
                                   uint32_t movieDurationMs) {
  size_t trak = moov.begin("trak");

  size_t tkhd = moov.beginFull("tkhd", 0, 0x000007);
  moov.u32(0);  // creation
  moov.u32(0);  // modification
  moov.u32(trackId);
  moov.u32(0);
  moov.u32(movieDurationMs);
  moov.u32(0);
  moov.u32(0);
  moov.u16(0);  // layer
  moov.u16(0);  // alternate group
  moov.u16(audio ? 0x0100 : 0);
  moov.u16(0);
  moov.matrix();
  moov.u32(audio ? 0 : (uint32_t(width) << 16));
  moov.u32(audio ? 0 : (uint32_t(height) << 16));
  moov.end(tkhd);

  size_t mdia = moov.begin("mdia");
  size_t mdhd = moov.beginFull("mdhd", 0, 0);
  moov.u32(0);
  moov.u32(0);
  moov.u32(mediaTimescale);
  moov.u32(uint32_t(mediaDuration));
  moov.u16(0x55c4);  // 'und'
  moov.u16(0);
  moov.end(mdhd);

  size_t hdlr = moov.beginFull("hdlr", 0, 0);
  moov.str("mhlr");
  moov.str(audio ? "soun" : "vide");
  moov.u32(0);
  moov.u32(0);
  moov.u32(0);
  {
    const char* name = audio ? "SoundHandler" : "VideoHandler";
    size_t n = std::strlen(name);
    moov.u8(uint8_t(n));
    moov.b.insert(moov.b.end(), name, name + n);
    moov.u8(0);
  }
  moov.end(hdlr);

  size_t minf = moov.begin("minf");
  if (audio) {
    size_t smhd = moov.beginFull("smhd", 0, 0);
    moov.u16(0);
    moov.u16(0);
    moov.end(smhd);
  } else {
    size_t vmhd = moov.beginFull("vmhd", 0, 1);
    moov.u16(0);
    moov.u16(0);
    moov.u16(0);
    moov.u16(0);
    moov.end(vmhd);
  }

  size_t dinf = moov.begin("dinf");
  size_t dref = moov.beginFull("dref", 0, 0);
  moov.u32(1);
  size_t url = moov.beginFull("url ", 0, 1);
  moov.end(url);
  moov.end(dref);
  moov.end(dinf);

  size_t stbl = moov.begin("stbl");
  size_t stsd = moov.beginFull("stsd", 0, 0);
  moov.u32(1);
  if (audio)
    writeAudioSampleEntry(moov);
  else
    writeVideoSampleEntry(moov);
  moov.end(stsd);

  if (audio) {
    // stts: every PCM frame lasts one time unit.
    size_t stts = moov.beginFull("stts", 0, 0);
    moov.u32(audioSamples ? 1 : 0);
    if (audioSamples) {
      moov.u32(audioSamples);
      moov.u32(1);
    }
    moov.end(stts);

    // stsc: runs of chunks holding the same number of samples.
    std::vector<std::pair<uint32_t, uint32_t>> runs;  // firstChunk, samplesPerChunk
    for (size_t i = 0; i < audioChunkSamples.size(); ++i) {
      if (runs.empty() || runs.back().second != audioChunkSamples[i]) {
        runs.emplace_back(uint32_t(i + 1), audioChunkSamples[i]);
      }
    }
    size_t stsc = moov.beginFull("stsc", 0, 0);
    moov.u32(uint32_t(runs.size()));
    for (auto& r : runs) {
      moov.u32(r.first);
      moov.u32(r.second);
      moov.u32(1);
    }
    moov.end(stsc);

    size_t stsz = moov.beginFull("stsz", 0, 0);
    moov.u32(uint32_t(audioChannels) * 2);  // constant sample size
    moov.u32(audioSamples);
    moov.end(stsz);

    size_t co64 = moov.beginFull("co64", 0, 0);
    moov.u32(uint32_t(audioOffsets.size()));
    for (uint64_t off : audioOffsets) moov.u64(off);
    moov.end(co64);
  } else {
    size_t stts = moov.beginFull("stts", 0, 0);
    moov.u32(videoFrames ? 1 : 0);
    if (videoFrames) {
      moov.u32(videoFrames);
      moov.u32(1);
    }
    moov.end(stts);

    size_t stsc = moov.beginFull("stsc", 0, 0);
    moov.u32(videoFrames ? 1 : 0);
    if (videoFrames) {
      moov.u32(1);
      moov.u32(1);
      moov.u32(1);
    }
    moov.end(stsc);

    size_t stsz = moov.beginFull("stsz", 0, 0);
    moov.u32(0);
    moov.u32(uint32_t(videoSizes.size()));
    for (uint32_t s : videoSizes) moov.u32(s);
    moov.end(stsz);

    size_t co64 = moov.beginFull("co64", 0, 0);
    moov.u32(uint32_t(videoOffsets.size()));
    for (uint64_t off : videoOffsets) moov.u64(off);
    moov.end(co64);
  }

  moov.end(stbl);
  moov.end(minf);
  moov.end(mdia);
  moov.end(trak);
}

MovRecorder::MovRecorder() : impl_(new Impl()) {}
MovRecorder::~MovRecorder() {
  abort();
  delete impl_;
}

bool MovRecorder::open(const std::string& path, int width, int height, int fps,
                       std::string& error) {
  abort();
  if (width <= 0 || height <= 0) {
    error = "invalid size";
    return false;
  }
  impl_->file = std::fopen(path.c_str(), "wb");
  if (!impl_->file) {
    error = "cannot create file";
    return false;
  }
  impl_->path = path;
  impl_->width = width;
  impl_->height = height;
  impl_->fps = fps > 0 ? fps : 30;

  // ftyp
  Box ftyp;
  size_t f = ftyp.begin("ftyp");
  ftyp.str("qt  ");
  ftyp.u32(0x00000200);
  ftyp.str("qt  ");
  ftyp.end(f);
  if (!impl_->writeBox(ftyp)) {
    error = "cannot write header";
    return false;
  }
  // mdat with a 64-bit size.
  impl_->mdatStart = std::ftell(impl_->file);
  // [size32 = 1]["mdat"][largesize64] : the 64-bit size is patched on close.
  uint8_t header[16] = {0, 0, 0, 1, 'm', 'd', 'a', 't', 0, 0, 0, 0, 0, 0, 0, 0};
  if (!writeAll(impl_->file, header, sizeof(header))) {
    error = "cannot write header";
    return false;
  }
  impl_->dataBytes = 0;
  return true;
}

bool MovRecorder::setAudioFormat(uint32_t sampleRate, uint8_t channels) {
  if (!impl_->file || impl_->audioSamples > 0) return false;
  if (sampleRate < 8000 || sampleRate > 400000 || channels < 1 || channels > 8) return false;
  impl_->audioConfigured = true;
  impl_->audioRate = sampleRate;
  impl_->audioChannels = channels;
  return true;
}

bool MovRecorder::isOpen() const { return impl_->file != nullptr; }

uint32_t MovRecorder::frameCount() const { return impl_->videoFrames; }

void MovRecorder::addFrame(const uint8_t* rgb, int jpegQuality) {
  if (!impl_->file || !rgb) return;
  std::vector<uint8_t> jpeg;
  if (!encodeJpeg(rgb, impl_->width, impl_->height, jpegQuality, jpeg)) return;
  long long offset = std::ftell(impl_->file);
  if (!writeAll(impl_->file, jpeg.data(), jpeg.size())) return;
  impl_->videoSizes.push_back(uint32_t(jpeg.size()));
  impl_->videoOffsets.push_back(uint64_t(offset));
  ++impl_->videoFrames;
  impl_->dataBytes += jpeg.size();
}

void MovRecorder::addAudio(const int16_t* interleaved, size_t frames) {
  if (!impl_->file || !interleaved || frames == 0) return;
  if (!impl_->audioConfigured) return;
  size_t bytes = frames * impl_->audioChannels * 2;
  long long offset = std::ftell(impl_->file);
  if (!writeAll(impl_->file, interleaved, bytes)) return;
  impl_->audioOffsets.push_back(uint64_t(offset));
  impl_->audioChunkSamples.push_back(uint32_t(frames));
  impl_->audioSamples += uint32_t(frames);
  impl_->dataBytes += bytes;
}

bool MovRecorder::close() {
  if (!impl_->file) return false;
  // Finalise the mdat size.
  long long end = std::ftell(impl_->file);
  uint64_t total = uint64_t(end - impl_->mdatStart);
  uint8_t sizeBuf[8];
  for (int i = 0; i < 8; ++i) sizeBuf[i] = uint8_t(total >> (56 - 8 * i));
  bool ok = std::fseek(impl_->file, impl_->mdatStart + 8, SEEK_SET) == 0 &&
            writeAll(impl_->file, sizeBuf, 8) &&
            std::fseek(impl_->file, long(end), SEEK_SET) == 0;

  const uint32_t movieDurationMs =
      uint32_t(uint64_t(impl_->videoFrames) * 1000 / uint64_t(impl_->fps));
  const uint32_t audioDurationMs =
      impl_->audioRate ? uint32_t(uint64_t(impl_->audioSamples) * 1000 / impl_->audioRate) : 0;

  Box moov;
  size_t m = moov.begin("moov");

  size_t mvhd = moov.beginFull("mvhd", 0, 0);
  moov.u32(0);  // creation
  moov.u32(0);  // modification
  moov.u32(1000);
  moov.u32(std::max(movieDurationMs, audioDurationMs));
  moov.u32(0x00010000);
  moov.u16(0x0100);
  moov.u16(0);
  moov.u32(0);
  moov.u32(0);
  moov.matrix();
  moov.u32(0);
  moov.u32(0);
  moov.u32(0);
  moov.u32(0);
  moov.u32(0);
  moov.u32(3);  // next track id
  moov.end(mvhd);

  impl_->writeTrack(moov, 1, false, uint32_t(impl_->fps), impl_->videoFrames, movieDurationMs);
  if (impl_->audioSamples > 0) {
    impl_->writeTrack(moov, 2, true, impl_->audioRate, impl_->audioSamples, audioDurationMs);
  }
  moov.end(m);

  ok = ok && std::fwrite(moov.b.data(), 1, moov.b.size(), impl_->file) == moov.b.size();
  std::fclose(impl_->file);
  impl_->file = nullptr;
  if (!ok) return false;
  return impl_->videoFrames > 0;
}

void MovRecorder::abort() {
  if (impl_->file) {
    std::fclose(impl_->file);
    impl_->file = nullptr;
  }
}

}  // namespace mpc
