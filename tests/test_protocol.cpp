#include "core/protocol.h"
#include "test_util.h"

using namespace mpc;

namespace {

std::vector<uint8_t> buildDescription(uint16_t w, uint16_t h, const std::string& name,
                                      uint8_t fps, uint8_t control) {
  Writer p;
  p.u16(w);
  p.u16(h);
  p.u8(0x18);
  for (int i = 0; i < 6; ++i) p.u8(uint8_t(0x02 + i));
  p.string8(name);
  p.u8(fps);
  p.u8(7);
  p.u8(control);
  return encodePacket(kOpScreenDesc, ByteView(p.data()));
}

std::vector<uint8_t> buildUpdate(uint16_t seq, uint16_t frame, int tiles) {
  Writer p;
  p.u16(seq);
  p.u16(frame);
  p.u8(1);
  p.u16(uint16_t(tiles));
  for (int i = 0; i < tiles; ++i) {
    p.u16(uint16_t(i * 16));
    p.u16(uint16_t(i * 8));
    p.u16(16);
    p.u16(16);
    p.u8(uint8_t(i % 5));
    p.u8(0);
    std::vector<uint8_t> body = {0xff, 0xd8, 0xff, uint8_t(i), 0xff, 0xd9};
    p.u32(uint32_t(body.size()));
    p.bytes(ByteView(body));
  }
  return encodePacket(kOpScreenUpdate, ByteView(p.data()));
}

}  // namespace

TEST(packet_roundtrip) {
  std::vector<uint8_t> raw = encodePacket(kOpPing, ByteView(reinterpret_cast<const uint8_t*>("x"),
                                                            1));
  CHECK_EQ(raw.size(), kPacketHeaderSize + 1);
  CHECK_EQ(int(raw[0]), int(kOpPing));
  CHECK_EQ(int(raw[1]), 1);
  CHECK_EQ(int(raw[2]), 0);

  size_t off = 0;
  Packet p;
  CHECK(decodePacket(raw, off, p) == FrameResult::Ok);
  CHECK_EQ(int(p.op), int(kOpPing));
  CHECK_EQ(p.payload.size(), size_t(1));
  CHECK_EQ(off, raw.size());
}

TEST(packet_partial_and_invalid) {
  std::vector<uint8_t> raw = encodePacket(kOpScreenUpdate, ByteView());
  // Truncated header.
  {
    std::vector<uint8_t> cut(raw.begin(), raw.begin() + 3);
    size_t off = 0;
    Packet p;
    CHECK(decodePacket(cut, off, p) == FrameResult::NeedMore);
  }
  // Truncated payload.
  {
    Writer w;
    w.u8(kOpScreenUpdate);
    w.u32(10);
    w.u8(0);
    size_t off = 0;
    Packet p;
    CHECK(decodePacket(w.data(), off, p) == FrameResult::NeedMore);
  }
  // Opcode out of range.
  {
    Writer w;
    w.u8(0);
    w.u32(0);
    size_t off = 0;
    Packet p;
    CHECK(decodePacket(w.data(), off, p) == FrameResult::Error);
  }
  // Oversized length.
  {
    Writer w;
    w.u8(kOpScreenUpdate);
    w.u32(0x7fffffffu);
    size_t off = 0;
    Packet p;
    CHECK(decodePacket(w.data(), off, p) == FrameResult::Error);
  }
}

TEST(stream_of_packets) {
  std::vector<uint8_t> buf;
  auto add = [&](std::vector<uint8_t> v) { buf.insert(buf.end(), v.begin(), v.end()); };
  uint8_t challenge[16];
  for (int i = 0; i < 16; ++i) challenge[i] = uint8_t(0x10 + i);
  add(encodePacket(kOpHello, ByteView(encodeHello(2, challenge))));
  add(buildDescription(1280, 720, "MPC", 30, 1));
  add(buildUpdate(1, 2, 3));
  size_t off = 0;
  Packet p;
  CHECK(decodePacket(buf, off, p) == FrameResult::Ok);
  CHECK_EQ(int(p.op), int(kOpHello));
  CHECK(decodePacket(buf, off, p) == FrameResult::Ok);
  CHECK_EQ(int(p.op), int(kOpScreenDesc));
  CHECK(decodePacket(buf, off, p) == FrameResult::Ok);
  CHECK_EQ(int(p.op), int(kOpScreenUpdate));
  CHECK_EQ(off, buf.size());
}

TEST(hello_requires_magic_and_version_at_offset_4) {
  uint8_t challenge[16];
  for (int i = 0; i < 16; ++i) challenge[i] = uint8_t(0x10 + i);
  std::vector<uint8_t> good = encodeHello(2, challenge);
  CHECK_EQ(good.size(), size_t(24));
  CHECK_EQ(int(good[0]), int('R'));
  CHECK_EQ(int(good[1]), int('S'));
  CHECK_EQ(int(good[2]), int('C'));
  CHECK_EQ(int(good[3]), int('R'));
  CHECK_EQ(int(good[4]), 2);
  CHECK_EQ(int(good[5]), 0);

  Hello h;
  CHECK(parseHello(ByteView(good), h));
  CHECK_EQ(int(h.version), 2);
  CHECK(std::memcmp(h.challenge, challenge, 16) == 0);

  // Version 3 is parsed but rejected by the client logic.
  std::vector<uint8_t> v3 = encodeHello(3, challenge);
  CHECK(parseHello(ByteView(v3), h));
  CHECK_EQ(int(h.version), 3);

  // No magic: this is what older builds of this rebuild mis-parsed.
  std::vector<uint8_t> noMagic = good;
  noMagic[0] = 'X';
  CHECK(!parseHello(ByteView(noMagic), h));

  // Too short.
  CHECK(!parseHello(ByteView(good).first(10), h));
}

TEST(screen_description_parse) {
  std::vector<uint8_t> raw = buildDescription(1920, 1080, "MPC Live", 25, 1);
  size_t off = 0;
  Packet p;
  CHECK(decodePacket(raw, off, p) == FrameResult::Ok);
  ScreenDescription d;
  CHECK(parseScreenDescription(ByteView(p.payload), d));
  CHECK_EQ(int(d.width), 1920);
  CHECK_EQ(int(d.height), 1080);
  CHECK_EQ(int(d.code), 0x18);
  CHECK(d.name == "MPC Live");
  CHECK_EQ(int(d.fps), 25);
  CHECK_EQ(int(d.control), 1);
  CHECK(d.valid);

  // Truncated / zero-size descriptions are rejected.
  ScreenDescription bad;
  CHECK(!parseScreenDescription(ByteView(p.payload).first(p.payload.size() - 2), bad));
  std::vector<uint8_t> zero(4, 0);
  CHECK(!parseScreenDescription(ByteView(zero), bad));
}

TEST(screen_update_parse) {
  std::vector<uint8_t> raw = buildUpdate(7, 9, 3);
  size_t off = 0;
  Packet p;
  CHECK(decodePacket(raw, off, p) == FrameResult::Ok);
  Update u;
  CHECK(parseUpdate(ByteView(p.payload), u));
  CHECK_EQ(int(u.seq), 7);
  CHECK_EQ(int(u.frame), 9);
  CHECK_EQ(u.tiles.size(), size_t(3));
  CHECK_EQ(u.tiles[0].payload.size(), size_t(6));
  CHECK_EQ(int(u.tiles[2].kind), 2);
  CHECK_EQ(int(u.tiles[2].payload[3]), 2);

  // Tiles that extend past the screen are accepted (clipped when blitting).
  CHECK(parseUpdate(ByteView(p.payload), u));
  // A tile count that cannot fit the payload is rejected.
  {
    Writer bad;
    bad.u16(1);
    bad.u16(1);
    bad.u8(0);
    bad.u16(60000);
    std::string detail;
    CHECK(!parseUpdate(ByteView(bad.data()), u, &detail));
    CHECK(detail.find("tile count") != std::string::npos);
  }
  // An unknown tile kind is rejected, with the offending index in the detail.
  {
    Writer bad;
    bad.u16(1);
    bad.u16(1);
    bad.u8(0);
    bad.u16(1);
    bad.u16(0);
    bad.u16(0);
    bad.u16(8);
    bad.u16(8);
    bad.u8(7);
    bad.u8(0);
    bad.u32(0);
    std::string detail;
    CHECK(!parseUpdate(ByteView(bad.data()), u, &detail));
    CHECK(detail.find("kind 7") != std::string::npos);
  }
}

TEST(update_len_ffff_means_rest) {
  Writer p;
  p.u16(1);
  p.u16(1);
  p.u8(0);
  p.u16(1);
  p.u16(0);
  p.u16(0);
  p.u16(8);
  p.u16(8);
  p.u8(0);
  p.u8(0);
  p.u32(0xFFFFFFFFu);
  const char tail[] = "abcdefgh";
  p.bytes(ByteView(reinterpret_cast<const uint8_t*>(tail), 8));
  Update u;
  CHECK(parseUpdate(ByteView(p.data()), u));
  CHECK_EQ(u.tiles.size(), size_t(1));
  CHECK_EQ(u.tiles[0].payload.size(), size_t(8));
}

TEST(audio_messages) {
  Writer f;
  f.u32(48000);
  f.u8(2);
  f.u8(0);
  AudioFormat af;
  CHECK(parseAudioFormat(ByteView(f.data()), af));
  CHECK_EQ(af.rate, 48000u);
  CHECK_EQ(int(af.channels), 2);
  CHECK_EQ(int(af.format), 0);

  Writer atLimit;
  atLimit.u32(384000);
  atLimit.u8(8);
  atLimit.u8(2);
  CHECK(parseAudioFormat(ByteView(atLimit.data()), af));

  Writer overLimit;
  overLimit.u32(384001);
  overLimit.u8(2);
  overLimit.u8(0);
  CHECK(!parseAudioFormat(ByteView(overLimit.data()), af));

  Writer trailing;
  trailing.u32(48000);
  trailing.u8(2);
  trailing.u8(0);
  trailing.u8(0);
  CHECK(!parseAudioFormat(ByteView(trailing.data()), af));

  Writer bad;
  bad.u32(1000);  // below the accepted 8000..384000 range
  bad.u8(2);
  bad.u8(0);
  CHECK(!parseAudioFormat(ByteView(bad.data()), af));

  Writer s;
  s.string8("PCM 16-bit");
  s.string8("48000 Hz, 2 channels");
  s.string8("silent");
  std::string a, b, c;
  CHECK(parseAudioStatus(ByteView(s.data()), a, b, c));
  CHECK(a == "PCM 16-bit");
  CHECK(b == "48000 Hz, 2 channels");
  CHECK(c == "silent");
}

TEST(login_payload_layout) {
  uint8_t key[32];
  deriveAuthKey("secret", key);
  uint8_t nonce[16];
  for (int i = 0; i < 16; ++i) nonce[i] = uint8_t(i);
  uint8_t challenge[16];
  for (int i = 0; i < 16; ++i) challenge[i] = uint8_t(0x10 + i);
  std::vector<uint8_t> p = encodeLoginPayload(key, challenge, nonce);
  CHECK_EQ(p.size(), size_t(50));
  for (int i = 0; i < 16; ++i) CHECK_EQ(int(p[size_t(i)]), i);
  // proof = HMAC(key, "RSCR-client" || serverChallenge || clientNonce)
  CHECK_HEX(p.data() + 16, 32,
            "a46546d39e3075ac856d58cede494dc7f9c4bd1d9cc5ad0faa46a9f0cb2c1afb");
  CHECK_EQ(int(p[48]), int(kLoginFlag0));
  CHECK_EQ(int(p[49]), int(kLoginFlag1));

  uint8_t server[32];
  makeServerProof(key, challenge, nonce, server);
  CHECK_HEX(server, 32,
            "a2f1db2e28be0cc3bf84162e43939ae3f66545e2a06614b3c64c58a90348c828");
  CHECK(constantTimeEqual(server, server, 32));
  uint8_t tampered[32];
  std::memcpy(tampered, server, 32);
  tampered[5] ^= 1;
  CHECK(!constantTimeEqual(server, tampered, 32));
}

TEST(login_reply_tagged_proof_or_message) {
  uint8_t proof[kProofLen];
  for (int i = 0; i < int(kProofLen); ++i) proof[i] = uint8_t(i);
  std::vector<uint8_t> ok;
  ok.push_back(1);
  ok.insert(ok.end(), proof, proof + kProofLen);
  uint8_t got[kProofLen];
  std::string message;
  CHECK(parseLoginReply(ByteView(ok), got, message) == LoginReply::Ok);
  CHECK(std::memcmp(got, proof, kProofLen) == 0);
  CHECK(message.empty());

  Writer m;
  m.u8(0);
  m.string8("authentication failed");
  CHECK(parseLoginReply(ByteView(m.data()), got, message) == LoginReply::Message);
  CHECK(message == "authentication failed");

  std::vector<uint8_t> truncated(ok.begin(), ok.end() - 1);
  CHECK(parseLoginReply(ByteView(truncated), got, message) == LoginReply::Invalid);
  CHECK(parseLoginReply(ByteView(), got, message) == LoginReply::Invalid);
}

TEST(client_encoders) {
  std::vector<uint8_t> ack = encodeAck(Update{7, 9, 0, {}, true});
  CHECK_EQ(ack.size(), size_t(5 + 4));
  CHECK_EQ(int(ack[0]), int(kOpUpdateAck));
  CHECK_EQ(int(ack[5]), 7);
  CHECK_EQ(int(ack[7]), 9);

  std::vector<uint8_t> params = encodeStreamParams(300, 0x1f);
  CHECK_EQ(int(params[0]), int(kOpStreamParams));
  CHECK_EQ(int(params[5]), 255);  // clamped
  CHECK_EQ(int(params[6]), 0x1f);

  std::vector<uint8_t> ping = encodePing(1234567890123LL);
  CHECK_EQ(ping.size(), size_t(5 + 8));
  int64_t v = 0;
  CHECK(parsePing(ByteView(ping.data() + 5, 8), v));
  CHECK_EQ(v, 1234567890123LL);

  // Input packet: u8 count, then 8-byte records (type, buttons, x, y, reserved).
  std::vector<uint8_t> key = encodeInputKey(0x41, true, 0x02);
  CHECK_EQ(int(key[0]), int(kOpInput));
  CHECK_EQ(int(key[1]), 9);          // count byte + one record
  CHECK_EQ(int(key[5]), 1);          // count
  CHECK_EQ(int(key[6]), int(kInputTypeKeyDown));
  CHECK_EQ(int(key[8]), 0x41);       // key code in x
  CHECK_EQ(int(key[10]), 0x02);      // modifiers in y

  std::vector<uint8_t> move = encodeInputMove(300, 200, 0);
  CHECK_EQ(int(move[5]), 1);
  CHECK_EQ(int(move[6]), int(kInputTypePointer));
  CHECK_EQ(int(move[7]), 0);
  CHECK_EQ(int(move[8]), 44);        // 300 = 0x012c
  CHECK_EQ(int(move[9]), 1);
  CHECK_EQ(int(move[10]), 200);

  std::vector<uint8_t> down = encodeInputButton(10, 20, 0, true);
  std::vector<uint8_t> up = encodeInputButton(10, 20, 0, false);
  CHECK_EQ(int(down[6]), int(kInputTypeDown));
  CHECK_EQ(int(up[6]), int(kInputTypeUp));

  std::vector<uint8_t> enable = encodeInputEnable();
  CHECK_EQ(int(enable[1]), 9);
  CHECK_EQ(int(enable[6]), int(kInputTypeState));

  // "Hi": shift down, H, H up, shift up, i, i up => 6 records.
  std::vector<uint8_t> text = encodeInputText("Hi");
  CHECK_EQ(int(text[1]), 1 + 8 * 6);
  CHECK_EQ(int(text[5]), 6);
  CHECK_EQ(int(text[6]), int(kInputTypeKeyDown));
  CHECK_EQ(int(text[8]), 0x2a);      // shift
  CHECK_EQ(int(text[16]), 0x23);     // H = 0x23
  CHECK_EQ(int(text[40]), 0x17);     // i = 0x17
}

TEST(client_state_requests_pcm_audio) {
  // The second byte is the accepted-format mask; the device picks the best
  // entry, so requesting PCM keeps the stream uncompressed and decodable.
  std::vector<uint8_t> packet = encodeClientState(true);
  CHECK(packet.size() >= 7);
  CHECK_EQ(int(packet[0]), int(kOpClientState));
  uint32_t len = uint32_t(packet[1]) | (uint32_t(packet[2]) << 8) |
                 (uint32_t(packet[3]) << 16) | (uint32_t(packet[4]) << 24);
  CHECK_EQ(int(len), 2);
  CHECK_EQ(int(packet[5]), 1);   // audio active
  CHECK_EQ(int(packet[6]), 0x01);  // PCM 16-bit only

  packet = encodeClientState(false, 0x07);
  CHECK_EQ(int(packet[5]), 0);
  CHECK_EQ(int(packet[6]), 0x07);
}

TEST_MAIN()
