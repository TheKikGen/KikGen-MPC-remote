#include "core/protocol.h"

#include <cstring>
#include <random>

#include "core/sha256.h"

namespace mpc {
namespace {
const char kKdfSalt[] = "remote-screen/v1";
const char kClientLabel[] = "RSCR-client";
const char kServerLabel[] = "RSCR-server";
}  // namespace

// --------------------------------------------------------------------------
// Framing
// --------------------------------------------------------------------------

std::vector<uint8_t> encodePacket(uint8_t op, ByteView payload) {
  std::vector<uint8_t> out;
  out.reserve(kPacketHeaderSize + payload.size);
  out.push_back(op);
  uint32_t n = uint32_t(payload.size);
  out.push_back(uint8_t(n));
  out.push_back(uint8_t(n >> 8));
  out.push_back(uint8_t(n >> 16));
  out.push_back(uint8_t(n >> 24));
  out.insert(out.end(), payload.begin(), payload.end());
  return out;
}

FrameResult decodePacket(const std::vector<uint8_t>& buf, size_t& offset, Packet& out,
                         size_t maxPayload) {
  if (buf.size() - offset < kPacketHeaderSize) return FrameResult::NeedMore;
  uint8_t op = buf[offset];
  uint32_t len = uint32_t(buf[offset + 1]) | (uint32_t(buf[offset + 2]) << 8) |
                 (uint32_t(buf[offset + 3]) << 16) | (uint32_t(buf[offset + 4]) << 24);
  if (op < 1 || op > 16) return FrameResult::Error;
  if (len > maxPayload) return FrameResult::Error;
  if (buf.size() - offset - kPacketHeaderSize < len) return FrameResult::NeedMore;
  out.op = op;
  out.payload.assign(buf.begin() + offset + kPacketHeaderSize,
                     buf.begin() + offset + kPacketHeaderSize + len);
  offset += kPacketHeaderSize + len;
  return FrameResult::Ok;
}

// --------------------------------------------------------------------------
// Authentication
// --------------------------------------------------------------------------

void deriveAuthKey(const std::string& password, uint8_t out[32]) {
  pbkdf2Sha256(password, kKdfSalt, 10000, out, 32);
}

namespace {
void makeProof(const uint8_t key[32], const char* label, size_t labelLen,
               const uint8_t serverChallenge[kNonceLen],
               const uint8_t clientNonce[kNonceLen], uint8_t out[kProofLen]) {
  const uint8_t* parts[3] = {reinterpret_cast<const uint8_t*>(label), serverChallenge,
                             clientNonce};
  const size_t lens[3] = {labelLen, kNonceLen, kNonceLen};
  hmacSha256(key, 32, parts, lens, 3, out);
}
}  // namespace

void makeClientProof(const uint8_t key[32], const uint8_t serverChallenge[kNonceLen],
                     const uint8_t clientNonce[kNonceLen], uint8_t out[kProofLen]) {
  makeProof(key, kClientLabel, sizeof(kClientLabel) - 1, serverChallenge, clientNonce, out);
}

void makeServerProof(const uint8_t key[32], const uint8_t serverChallenge[kNonceLen],
                     const uint8_t clientNonce[kNonceLen], uint8_t out[kProofLen]) {
  makeProof(key, kServerLabel, sizeof(kServerLabel) - 1, serverChallenge, clientNonce, out);
}

void randomNonce(uint8_t out[kNonceLen]) {
  std::random_device rd;
  for (size_t i = 0; i < kNonceLen; ++i) out[i] = uint8_t(rd());
}

std::vector<uint8_t> encodeLoginPayload(const uint8_t key[32],
                                        const uint8_t serverChallenge[kNonceLen],
                                        const uint8_t clientNonce[kNonceLen]) {
  std::vector<uint8_t> out(kNonceLen + kProofLen + 2);
  std::memcpy(out.data(), clientNonce, kNonceLen);
  makeClientProof(key, serverChallenge, clientNonce, out.data() + kNonceLen);
  out[kNonceLen + kProofLen] = kLoginFlag0;
  out[kNonceLen + kProofLen + 1] = kLoginFlag1;
  return out;
}

bool constantTimeEqual(const uint8_t* a, const uint8_t* b, size_t n) {
  uint8_t diff = 0;
  for (size_t i = 0; i < n; ++i) diff |= uint8_t(a[i] ^ b[i]);
  return diff == 0;
}

// --------------------------------------------------------------------------
// Parsers
// --------------------------------------------------------------------------

bool parseHello(ByteView payload, Hello& out) {
  out = Hello{};
  if (payload.size < kHelloMinSize) return false;
  if (std::memcmp(payload.data, kHelloMagic, 4) != 0) return false;
  Reader r(ByteView(payload.data + 4, payload.size - 4));
  Hello h;
  h.version = r.u16();
  h.field6 = r.u16();
  ByteView challenge = r.bytes(16);
  if (!r.ok()) return false;
  std::memcpy(h.challenge, challenge.data, 16);
  out = h;
  return true;
}

std::vector<uint8_t> encodeHello(uint16_t version, const uint8_t challenge[16]) {
  Writer w;
  w.bytes(ByteView(reinterpret_cast<const uint8_t*>(kHelloMagic), 4));
  w.u16(version);
  w.u16(0);  // field6
  w.bytes(ByteView(challenge, 16));
  return w.data();
}

LoginReply parseLoginReply(ByteView payload, uint8_t proof[kProofLen],
                           std::string& message) {
  message.clear();
  if (payload.size < 1) return LoginReply::Invalid;
  if (payload.data[0] == 0) {
    // Tag 0: length-prefixed text instead of a proof.
    Reader r(ByteView(payload.data + 1, payload.size - 1));
    message = r.string8();
    return r.ok() ? LoginReply::Message : LoginReply::Invalid;
  }
  if (payload.size < 1 + kProofLen) return LoginReply::Invalid;
  std::memcpy(proof, payload.data + 1, kProofLen);
  return LoginReply::Ok;
}

bool parseScreenDescription(ByteView payload, ScreenDescription& out) {
  out = ScreenDescription{};
  Reader r(payload);
  ScreenDescription d;
  d.width = r.u16();
  d.height = r.u16();
  d.code = r.u8();
  ByteView params = r.bytes(6);
  if (!r.ok()) return false;
  std::memcpy(d.params, params.data, 6);
  d.name = r.string8();
  if (!r.ok()) return false;
  d.fps = r.u8();
  d.field31 = r.u8();
  d.control = r.u8();
  if (!r.ok()) return false;
  if (d.width == 0 || d.height == 0) return false;
  if (d.width > 8192 || d.height > 8192) return false;
  d.valid = true;
  out = d;
  return true;
}

bool parseUpdate(ByteView payload, Update& out, std::string* detail) {
  out = Update{};
  if (detail) detail->clear();
  Reader r(payload);
  Update u;
  u.seq = r.u16();
  u.frame = r.u16();
  u.flags = r.u8();
  uint16_t count = r.u16();
  if (!r.ok()) {
    if (detail) *detail = "header too short (" + std::to_string(payload.size) + " bytes)";
    return false;
  }
  // Every tile needs 14 bytes; a larger count cannot fit in the payload.
  if (size_t(count) > payload.size / 14 + 1) {
    if (detail) *detail = "tile count " + std::to_string(count) + " exceeds payload";
    return false;
  }
  u.tiles.reserve(count);
  for (uint16_t i = 0; i < count; ++i) {
    Tile t;
    t.x = r.u16();
    t.y = r.u16();
    t.w = r.u16();
    t.h = r.u16();
    t.kind = r.u8();
    t.flags = r.u8();
    uint32_t len = r.u32();
    if (!r.ok()) {
      if (detail) *detail = "tile " + std::to_string(i) + " truncated header";
      return false;
    }
    if (t.kind > 4) {
      if (detail) *detail = "tile " + std::to_string(i) + " kind " + std::to_string(t.kind);
      return false;
    }
    if (len == 0xFFFFFFFFu) {
      ByteView rest = r.rest();
      t.payload.assign(rest.begin(), rest.end());
    } else {
      if (len > r.remaining()) {
        if (detail)
          *detail = "tile " + std::to_string(i) + " length " + std::to_string(len) +
                    " > " + std::to_string(r.remaining()) + " remaining";
        return false;
      }
      ByteView body = r.bytes(len);
      t.payload.assign(body.begin(), body.end());
    }
    u.tiles.push_back(std::move(t));
  }
  u.valid = true;
  out = std::move(u);
  return true;
}

bool parseAudioFormat(ByteView payload, AudioFormat& out) {
  out = AudioFormat{};
  Reader r(payload);
  AudioFormat f;
  f.rate = r.u32();
  f.channels = r.u8();
  f.format = r.u8();
  if (!r.ok() || !r.empty()) return false;
  if (f.rate < 8000 || f.rate > 384000) return false;
  if (f.channels < 1 || f.channels > 8) return false;
  if (f.format > 2) return false;
  f.valid = true;
  out = f;
  return true;
}

bool parseAudioStatus(ByteView payload, std::string& a, std::string& b, std::string& c) {
  Reader r(payload);
  a = r.string8();
  b = r.string8();
  c = r.string8();
  return r.ok();
}

bool parseLengthPrefixedString(ByteView payload, std::string& out) {
  Reader r(payload);
  out = r.string8();
  return r.ok();
}

bool parsePing(ByteView payload, int64_t& stampMs) {
  Reader r(payload);
  stampMs = r.i64();
  return r.ok();
}

// --------------------------------------------------------------------------
// Client -> server encoders
// --------------------------------------------------------------------------

std::vector<uint8_t> encodeAck(const Update& u) {
  Writer w;
  w.u16(u.seq);
  w.u16(u.frame);
  return encodePacket(kOpUpdateAck, ByteView(w.data()));
}

std::vector<uint8_t> encodeStreamParams(int maxFps, uint8_t quality) {
  Writer w;
  w.u8(uint8_t(maxFps < 0 ? 0 : (maxFps > 255 ? 255 : maxFps)));
  w.u8(quality);
  return encodePacket(kOpStreamParams, ByteView(w.data()));
}

std::vector<uint8_t> encodePing(int64_t stampMs) {
  Writer w;
  w.i64(stampMs);
  return encodePacket(kOpPing, ByteView(w.data()));
}

std::vector<uint8_t> encodePong(int64_t stampMs) {
  Writer w;
  w.i64(stampMs);
  return encodePacket(kOpPong, ByteView(w.data()));
}

std::vector<uint8_t> encodeClientState(bool audioActive, uint8_t audioFormats) {
  Writer w;
  w.u8(audioActive ? 1 : 0);
  // Bit mask of the audio formats the client accepts: 0x01 PCM 16-bit,
  // 0x02 IMA ADPCM, 0x04 "lossless" (FLAC). The device picks the highest
  // quality available, so asking for PCM gets a plain uncompressed stream.
  w.u8(audioFormats ? audioFormats : 0x07);
  return encodePacket(kOpClientState, ByteView(w.data()));
}

std::vector<uint8_t> encodeInputPacket(const std::vector<InputEvent>& events) {
  Writer w;
  w.u8(uint8_t(events.size() < 255 ? events.size() : 255));
  for (const InputEvent& e : events) {
    w.u8(e.type);
    w.u8(e.buttons);
    w.u16(e.x);
    w.u16(e.y);
    w.u16(e.reserved);
  }
  return encodePacket(kOpInput, ByteView(w.data()));
}

std::vector<uint8_t> encodeInputEnable() {
  InputEvent e;
  e.type = kInputTypeState;
  return encodeInputPacket({e});
}

std::vector<uint8_t> encodeInputMove(uint16_t x, uint16_t y, uint8_t buttons) {
  InputEvent e;
  e.type = kInputTypePointer;
  e.buttons = buttons;
  e.x = x;
  e.y = y;
  return encodeInputPacket({e});
}

std::vector<uint8_t> encodeInputButton(uint16_t x, uint16_t y, uint8_t button, bool down,
                                       uint8_t buttonsAfter) {
  InputEvent e;
  e.type = down ? kInputTypeDown : kInputTypeUp;
  e.x = x;
  e.y = y;
  // The captured records carry the button in the buttons field:
  // 0 = left (observed), 1 and 2 = the other buttons.
  e.buttons = buttonsAfter == 0xff ? uint8_t(button & 3) : buttonsAfter;
  return encodeInputPacket({e});
}

std::vector<uint8_t> encodeInputWheel(uint16_t x, uint16_t y, int16_t delta) {
  InputEvent e;
  e.type = kInputTypeWheel;
  e.x = x;
  e.y = y;
  e.reserved = uint16_t(delta);
  return encodeInputPacket({e});
}

std::vector<uint8_t> encodeInputKey(uint16_t keyCode, bool down, uint8_t modifiers) {
  InputEvent e;
  e.type = down ? kInputTypeKeyDown : kInputTypeKeyUp;
  e.x = keyCode;
  e.y = modifiers;
  return encodeInputPacket({e});
}

int scanCodeForAscii(uint8_t c, bool& shift) {
  shift = false;
  static const uint8_t kLetters[26] = {0x1e, 0x30, 0x2e, 0x20, 0x12, 0x21, 0x22,
                                       0x23, 0x17, 0x24, 0x25, 0x26, 0x32, 0x31,
                                       0x18, 0x19, 0x10, 0x13, 0x1f, 0x14, 0x16,
                                       0x2f, 0x11, 0x2d, 0x15, 0x2c};
  if (c >= 'a' && c <= 'z') return kLetters[c - 'a'];
  if (c >= 'A' && c <= 'Z') {
    shift = true;
    return kLetters[c - 'A'];
  }
  if (c >= '1' && c <= '9') return uint8_t(0x02 + (c - '1'));
  if (c == '0') return 0x0b;
  switch (c) {
    case ' ': return 0x39;
    case '\n': case '\r': return 0x1c;
    case '\t': return 0x0f;
    case '\b': return 0x0e;
    case '-': return 0x0c;
    case '=': return 0x0d;
    case '[': return 0x1a;
    case ']': return 0x1b;
    case ';': return 0x27;
    case '\'': return 0x28;
    case '`': return 0x29;
    case '\\': return 0x2b;
    case ',': return 0x33;
    case '.': return 0x34;
    case '/': return 0x35;
    case '!': shift = true; return 0x02;
    case '@': shift = true; return 0x03;
    case '#': shift = true; return 0x04;
    case '$': shift = true; return 0x05;
    case '%': shift = true; return 0x06;
    case '^': shift = true; return 0x07;
    case '&': shift = true; return 0x08;
    case '*': shift = true; return 0x09;
    case '(': shift = true; return 0x0a;
    case ')': shift = true; return 0x0b;
    case '_': shift = true; return 0x0c;
    case '+': shift = true; return 0x0d;
    case ':': shift = true; return 0x27;
    case '"': shift = true; return 0x28;
    case '<': shift = true; return 0x33;
    case '>': shift = true; return 0x34;
    case '?': shift = true; return 0x35;
    default: return -1;
  }
}

std::vector<uint8_t> encodeInputText(const std::string& utf8) {
  std::vector<InputEvent> events;
  for (unsigned char ch : utf8) {
    bool shift = false;
    int scan = scanCodeForAscii(ch, shift);
    if (scan < 0) continue;
    InputEvent s;
    s.type = kInputTypeKeyDown;
    s.x = 0x2a;  // left shift
    if (shift) events.push_back(s);
    InputEvent down;
    down.type = kInputTypeKeyDown;
    down.x = uint16_t(scan);
    events.push_back(down);
    InputEvent up = down;
    up.type = kInputTypeKeyUp;
    events.push_back(up);
    if (shift) {
      InputEvent su = s;
      su.type = kInputTypeKeyUp;
      events.push_back(su);
    }
  }
  return encodeInputPacket(events);
}

}  // namespace mpc
