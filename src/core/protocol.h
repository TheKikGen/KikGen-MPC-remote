// Reconstructed "remote screen" protocol v2 (service shipped with viewer 1.5.0).
//
// Wire format of every message:
//     [opcode: u8][payload length: u32 little-endian][payload]
// Opcodes are 1..16.  See docs/PROTOCOL.md for the evidence behind each field.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "core/bytes.h"

namespace mpc {

constexpr uint8_t kProtocolVersion = 2;
constexpr uint16_t kDefaultPort = 7447;
constexpr size_t kMaxPayload = 16u * 1024u * 1024u;
constexpr size_t kPacketHeaderSize = 5;

enum Op : uint8_t {
  kOpHello = 0x01,         // S->C  greeting, u16 protocol version
  kOpLogin = 0x02,         // C->S  nonce(16) || clientProof(32)
  kOpLoginOk = 0x03,       // S->C  serverProof(32)
  kOpScreenDesc = 0x04,    // S->C  screen/device description
  kOpScreenUpdate = 0x05,  // S->C  dirty rectangles with JPEG payloads
  kOpUpdateAck = 0x06,     // C->S  u32 echo of the update header
  kOpClientHello = 0x07,   // C->S  stream start request (payload opaque)
  kOpStreamParams = 0x08,  // C->S  u8 max fps, u8 quality (0x1F observed)
  kOpPing = 0x09,          // C->S / S->C  i64 timestamp in milliseconds
  kOpPong = 0x0A,          // echo of kOpPing
  kOpRefuse = 0x0B,        // S->C  u8 length + text (refusal / close reason)
  kOpInput = 0x0C,         // C->S  pointer/keyboard events (see encodeInput)
  kOpClientState = 0x0D,   // C->S  u8 audioActive, u8 0x07
  kOpAudioFormat = 0x0E,   // S->C  u32 rate, u8 channels, u8 format
  kOpAudioData = 0x0F,     // S->C  encoded audio frame
  kOpAudioStatus = 0x10,   // S->C  three u8-length-prefixed strings
};

// --------------------------------------------------------------------------
// Framing
// --------------------------------------------------------------------------

std::vector<uint8_t> encodePacket(uint8_t op, ByteView payload);

struct Packet {
  uint8_t op = 0;
  std::vector<uint8_t> payload;
};

enum class FrameResult { NeedMore, Ok, Error };

// Consumes one packet from `buf` starting at `offset`.  On Ok, `offset` is
// advanced past it.
FrameResult decodePacket(const std::vector<uint8_t>& buf, size_t& offset, Packet& out,
                         size_t maxPayload = kMaxPayload);

// --------------------------------------------------------------------------
// Authentication
// --------------------------------------------------------------------------
//
// key          = PBKDF2-HMAC-SHA256(password, salt="remote-screen/v1", 10000, 32)
// clientProof  = HMAC-SHA256(key, "RSCR-client" || nonce)
// serverProof  = HMAC-SHA256(key, "RSCR-server" || nonce)
//
// The label ordering is an assumption: the binary builds the label and the
// nonce in that order in its HMAC helper arguments, but a reversed order
// cannot be excluded statically.

constexpr size_t kNonceLen = 16;
constexpr size_t kProofLen = 32;

void deriveAuthKey(const std::string& password, uint8_t out[32]);
// Both proofs hash label || server challenge (from the greeting) || client nonce.
void makeClientProof(const uint8_t key[32], const uint8_t serverChallenge[kNonceLen],
                     const uint8_t clientNonce[kNonceLen], uint8_t out[kProofLen]);
void makeServerProof(const uint8_t key[32], const uint8_t serverChallenge[kNonceLen],
                     const uint8_t clientNonce[kNonceLen], uint8_t out[kProofLen]);
void randomNonce(uint8_t out[kNonceLen]);

// nonce(16) || clientProof(32) || 0x1F || 0x01
//
// The two trailing bytes are constants written by the original right after the
// proof (0x1F at offset 48, 0x01 at offset 49) and appended by its packet
// builder; the request is 50 bytes long.
constexpr uint8_t kLoginFlag0 = 0x1F;
constexpr uint8_t kLoginFlag1 = 0x01;

std::vector<uint8_t> encodeLoginPayload(const uint8_t key[32],
                                        const uint8_t serverChallenge[kNonceLen],
                                        const uint8_t clientNonce[kNonceLen]);
bool constantTimeEqual(const uint8_t* a, const uint8_t* b, size_t n);

// --------------------------------------------------------------------------
// Messages
// --------------------------------------------------------------------------

struct ScreenDescription {
  uint16_t width = 0;
  uint16_t height = 0;
  uint8_t code = 0;      // wire byte at offset 4 (observed set {0x10,0x18,0x20})
  uint8_t params[6]{};   // opaque tile/geometry parameters
  std::string name;      // device display name
  uint8_t fps = 0;
  uint8_t field31 = 0;
  uint8_t control = 0;   // non-zero: device accepts remote control
  bool valid = false;
};

struct Tile {
  uint16_t x = 0, y = 0, w = 0, h = 0;
  uint8_t kind = 0;   // 0..4
  uint8_t flags = 0;
  std::vector<uint8_t> payload;  // JPEG bitstream
};

struct Update {
  uint16_t seq = 0;      // echoed back in the ack
  uint16_t frame = 0;
  uint8_t flags = 0;
  std::vector<Tile> tiles;
  bool valid = false;
};

struct AudioFormat {
  uint32_t rate = 0;
  uint8_t channels = 0;
  uint8_t format = 0;   // 0 = PCM 16-bit, 1 = IMA ADPCM, 2 = lossless
  bool valid = false;
};

// The greeting is a service banner: "RSCR" magic, then the protocol version as
// a u16 at offset 4 (the original validates exactly this), then 18 more bytes
// (semantics unknown; the original only stores them).
constexpr char kHelloMagic[5] = "RSCR";
constexpr size_t kHelloMinSize = 24;

struct Hello {
  uint16_t version = 0;
  uint16_t field6 = 0;
  uint8_t challenge[16] = {0};  // server nonce, at payload offset 8
};

bool parseHello(ByteView payload, Hello& out);
std::vector<uint8_t> encodeHello(uint16_t version, const uint8_t challenge[16]);

// Login reply: a tag byte then either a 32-byte server proof (tag != 0) or a
// length-prefixed message (tag == 0).
enum class LoginReply { Ok, Message, Invalid };
LoginReply parseLoginReply(ByteView payload, uint8_t proof[kProofLen], std::string& message);
bool parseScreenDescription(ByteView payload, ScreenDescription& out);
// Structural validation only: the original accepts tiles that extend past the
// screen and clips them when blitting, and it does not limit the tile count.
// `detail` receives a short reason on failure (for diagnostics).
bool parseUpdate(ByteView payload, Update& out, std::string* detail = nullptr);
bool parseAudioFormat(ByteView payload, AudioFormat& out);
bool parseAudioStatus(ByteView payload, std::string& a, std::string& b, std::string& c);
bool parseLengthPrefixedString(ByteView payload, std::string& out);
bool parsePing(ByteView payload, int64_t& stampMs);

// --------------------------------------------------------------------------
// Client -> server encoders
// --------------------------------------------------------------------------

std::vector<uint8_t> encodeAck(const Update& u);
std::vector<uint8_t> encodeStreamParams(int maxFps, uint8_t quality);
std::vector<uint8_t> encodePing(int64_t stampMs);
std::vector<uint8_t> encodePong(int64_t stampMs);
std::vector<uint8_t> encodeClientState(bool audioActive, uint8_t audioFormats = 0x01);

// Input packet (opcode 0x0C), as captured from the original:
//   u8 count, then count records of 8 bytes:
//     u8 type, u8 buttons, u16 x, u16 y, u16 reserved
// Observed types: 3 = pointer move, 4 = left button down, 5 = left button up,
// 6 = wheel, 7 = control state marker (sent when control is enabled/disabled),
// 8/9 = key down/up (key code in x).
enum InputType : uint8_t {
  kInputTypePointer = 3,
  kInputTypeDown = 4,
  kInputTypeUp = 5,
  kInputTypeWheel = 6,   // x,y = cursor, reserved = signed wheel delta
  kInputTypeState = 7,
  kInputTypeKeyDown = 8,
  kInputTypeKeyUp = 9,
};

struct InputEvent {
  uint8_t type = 0;
  uint8_t buttons = 0;
  uint16_t x = 0;
  uint16_t y = 0;
  uint16_t reserved = 0;
};

std::vector<uint8_t> encodeInputPacket(const std::vector<InputEvent>& events);
std::vector<uint8_t> encodeInputEnable();
std::vector<uint8_t> encodeInputMove(uint16_t x, uint16_t y, uint8_t buttons);
std::vector<uint8_t> encodeInputButton(uint16_t x, uint16_t y, uint8_t button, bool down,
                                       uint8_t buttonsAfter = 0xff);
std::vector<uint8_t> encodeInputWheel(uint16_t x, uint16_t y, int16_t delta);
std::vector<uint8_t> encodeInputKey(uint16_t keyCode, bool down, uint8_t modifiers = 0);
// Keys are PC scan codes (set 1); Shift is sent as its own key (0x2A).
int scanCodeForAscii(uint8_t c, bool& shift);
std::vector<uint8_t> encodeInputText(const std::string& utf8);

}  // namespace mpc
