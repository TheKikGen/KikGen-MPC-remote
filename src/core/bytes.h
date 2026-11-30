// Little-endian byte readers/writers for the remote-screen wire format.
// No dependencies, no exceptions; a failed read poisons the reader.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace mpc {

using Bytes = std::vector<uint8_t>;

struct ByteView {
  const uint8_t* data = nullptr;
  size_t size = 0;

  ByteView() = default;
  ByteView(const uint8_t* d, size_t n) : data(d), size(n) {}
  explicit ByteView(const std::vector<uint8_t>& v) : data(v.data()), size(v.size()) {}

  const uint8_t* begin() const { return data; }
  const uint8_t* end() const { return data + size; }
  bool empty() const { return size == 0; }
  uint8_t operator[](size_t i) const { return data[i]; }
  ByteView first(size_t n) const { return ByteView(data, n < size ? n : size); }
};

class Reader {
 public:
  explicit Reader(ByteView v) : v_(v) {}

  bool ok() const { return ok_; }
  size_t pos() const { return pos_; }
  size_t remaining() const { return ok_ ? v_.size - pos_ : 0; }
  bool empty() const { return remaining() == 0; }

  uint8_t u8() {
    if (!need(1)) return 0;
    return v_.data[pos_++];
  }
  uint16_t u16() {
    if (!need(2)) return 0;
    uint16_t v = uint16_t(v_.data[pos_] | (v_.data[pos_ + 1] << 8));
    pos_ += 2;
    return v;
  }
  uint32_t u32() {
    if (!need(4)) return 0;
    uint32_t v = uint32_t(v_.data[pos_]) | (uint32_t(v_.data[pos_ + 1]) << 8) |
                 (uint32_t(v_.data[pos_ + 2]) << 16) | (uint32_t(v_.data[pos_ + 3]) << 24);
    pos_ += 4;
    return v;
  }
  uint64_t u64() {
    uint64_t lo = u32();
    uint64_t hi = u32();
    return lo | (hi << 32);
  }
  int64_t i64() { return int64_t(u64()); }

  ByteView bytes(size_t n) {
    if (!need(n)) return {};
    ByteView out(v_.data + pos_, n);
    pos_ += n;
    return out;
  }
  ByteView rest() { return bytes(remaining()); }

  // One-byte length prefix followed by raw bytes (used inside several messages).
  std::string string8() {
    uint8_t n = u8();
    if (!ok_) return {};
    ByteView b = bytes(n);
    if (!ok_) return {};
    return std::string(reinterpret_cast<const char*>(b.data), b.size);
  }

  bool skip(size_t n) { return need(n) ? (pos_ += n, true) : false; }

 private:
  bool need(size_t n) {
    if (!ok_) return false;
    if (v_.size - pos_ < n) {
      ok_ = false;
      return false;
    }
    return true;
  }

  ByteView v_;
  size_t pos_ = 0;
  bool ok_ = true;
};

class Writer {
 public:
  void u8(uint8_t v) { b_.push_back(v); }
  void u16(uint16_t v) {
    b_.push_back(uint8_t(v));
    b_.push_back(uint8_t(v >> 8));
  }
  void u32(uint32_t v) {
    for (int i = 0; i < 4; ++i) b_.push_back(uint8_t(v >> (8 * i)));
  }
  void u64(uint64_t v) {
    for (int i = 0; i < 8; ++i) b_.push_back(uint8_t(v >> (8 * i)));
  }
  void i64(int64_t v) { u64(uint64_t(v)); }
  void bytes(ByteView v) { b_.insert(b_.end(), v.begin(), v.end()); }
  void string8(const std::string& s) {
    u8(uint8_t(s.size() > 255 ? 255 : s.size()));
    b_.insert(b_.end(), s.begin(), s.begin() + (s.size() > 255 ? 255 : s.size()));
  }

  std::vector<uint8_t>& data() { return b_; }
  const std::vector<uint8_t>& data() const { return b_; }
  size_t size() const { return b_.size(); }

 private:
  std::vector<uint8_t> b_;
};

}  // namespace mpc
