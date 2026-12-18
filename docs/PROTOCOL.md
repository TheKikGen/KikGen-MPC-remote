# Remote-screen wire protocol v2 (reconstructed)

Target: `MPC Remote Screen Viewer.exe` 1.5.0 (SHA-256
`60a9170c4b9a4f24da5c8187c432564b2f3ad7dbaa35a5ceadb6c6a58d66aedf`).

Every statement is tagged:

* **[observed]** — read directly in the decompiled client (`0x1400373C0` and helpers);
* **[inferred]** — consistent with the observed code but not proven;
* **[assumed]** — chosen by this rebuild because the original does not reveal it.

TCP, default port **7447** (`0x1D17` in `ScreenConnection::ScreenConnection`,
`0x140035E00`). The client uses one socket, non-blocking receive with `select`
and a 64 KiB read buffer.

## Framing

```
+--------+---------------------+-----------------+
| opcode | payload length (u32) | payload         |
| u8     | little-endian        | length bytes    |
+--------+---------------------+-----------------+
```

* **[observed]** the builder (`0x1402C5320`) allocates `payload + 5`, writes the
  opcode, then the 32-bit length byte by byte (LSB first), then the payload.
* **[observed]** the parser (`0x1402C5480`) accepts opcodes 1..16 only, rejects a
  length above an internal maximum, and waits for `length + 5` bytes.
* Messages are streamed back-to-back; a receiver must reassemble from TCP.

## Opcodes

| # | direction | meaning | status |
|---|---|---|---|
| `0x01` | S→C | greeting / protocol version | observed |
| `0x02` | C→S | login (nonce + client proof) | observed |
| `0x03` | S→C | login accepted (+ server proof) | observed |
| `0x04` | S→C | screen & device description | observed |
| `0x05` | S→C | screen update (rectangles with JPEG) | observed |
| `0x06` | C→S | update acknowledgement | observed |
| `0x07` | C→S | stream start | observed (payload opaque) |
| `0x08` | C→S | stream parameters (fps cap, quality) | observed |
| `0x09` | both | ping (i64 milliseconds) | observed |
| `0x0A` | both | pong (echo) | observed |
| `0x0B` | S→C | refusal / close reason (string) | observed |
| `0x0C` | C→S | input events | observed |
| `0x0D` | C→S | client state (audio flag, `0x07`) | observed |
| `0x0E` | S→C | audio stream format | observed |
| `0x0F` | S→C | audio data | observed |
| `0x10` | S→C | audio status (three strings) | observed |

Server greetings, logins and descriptions are exchanged before the update loop; the
loop dispatches opcodes `0x04`–`0x10` through a jump table (`0x140038FD4`) and
ignores the others.

## 1. Greeting (S→C `0x01`)

The greeting is the service banner: a four-byte magic, then the protocol version,
then an 18-byte block the client only stores.

```
offset 0   char    magic[4] = "RSCR"      // 0x52 0x53 0x43 0x52
offset 4   u16     version                // must be 2
offset 6   u16     field6
offset 8   u8      challenge[16]          // server nonce, feeds both HMACs
                              // 24 bytes minimum
```

**[observed]** parser `0x1402C6000` requires `size >= 24`, checks
`*(u32*)payload == 0x52435352` ("RSCR"), then builds `{u16 version, u16 field6,
u8 challenge[16]}` from `payload[4..23]`; the caller (`0x1400373C0`) compares the
version with `2` and passes `&challenge` (and the client nonce) to both HMAC
helpers.

> **Correction.** An earlier revision of this document (and of the first builds of
> the reimplementation) treated the version as a `u16` at offset 0 and ignored the
> magic. A real MPC answered with the magic, so the version read as `0x5352` and
> the client reported "Incompatible protocol version". The layout above is the
> verified one; `--probe` prints it for any device.

## 2. Login (C→S `0x02`)

```
u8  nonce[16]        // fresh random value, std::random_device
u8  client_proof[32] // HMAC-SHA256(key, "RSCR-client" || nonce)
u8  0x1F             // constant, appended by the packet builder
u8  0x01             // constant, appended by the packet builder
                     // total: 50 bytes
```

**[observed]** `0x1402C9440` fills 16 random bytes; `0x1402C8590` computes the
32-byte HMAC with label `"RSCR-client"`; the builder (`0x1402C4F30`) then appends
`nonce`, `proof`, the byte at source offset `0x30` (`0x1F`, written at
`0x1400378E8`) and, because the byte at offset `0x31` is non-zero, that byte
(`0x01`, written at `0x140037905`).

The proof covers **both** nonces — the server challenge first, then the client
nonce (`0x1402C9280` appends `param_4` and `param_5`, each 16 bytes, to the
label):

```
clientProof = HMAC-SHA256(key, "RSCR-client" || challenge || clientNonce)
```

## 2. Login (C→S `0x02`)

```
u8  nonce[16]        // fresh random value, std::random_device
u8  client_proof[32] // HMAC-SHA256(key, "RSCR-client" || nonce)
```

**[observed]** the client generates 16 random bytes (`0x1402C9440`), computes a
32-byte HMAC (`0x1402C8590`, label `"RSCR-client"`, 11 bytes) and sends both.
**[assumed]** the concatenation order label-then-nonce (the helper receives the
label first, but the final payload was reshuffled by inlining).

Key derivation (`0x1402C86B0`, label `"remote-screen/v1"`, **10 000 iterations**):

```
key = PBKDF2-HMAC-SHA256(password, salt = "remote-screen/v1", c = 10000, dkLen = 32)
```

**[observed]** this is exactly PBKDF2-HMAC-SHA256: `0x1402C8EB0` appends the
big-endian block index `00 00 00 01` to the label, iterates
`U(i) = HMAC(password, U(i-1))` 10 000 times and XORs the results (one 32-byte
block).

## 3. Login result

The reply is a tagged union: a tag byte, then either the proof or a message.

Accepted (S→C `0x03`):

```
u8 tag               // non-zero: a proof follows (the original sends 1)
u8 server_proof[32]  // HMAC-SHA256(key, "RSCR-server" || challenge || clientNonce)
```

**[observed]** parser `0x1402C5610` branches on the first byte: non-zero means
"32-byte proof at offset 1", zero means "`u8 length` + text at offset 1" (stored in
the result as a string). The caller compares the proof with its own computation
(`0x1402C9470`, label `"RSCR-server"`) using an XOR accumulator and aborts with
"The server could not prove it knows the password - not connecting".

A tag of `0` carries a message instead; this build reports it as
`Login failed: <text>`.

Refused (S→C `0x0B`):

```
u8 length
u8 text[length]
```

**[observed]** the text is shown as `Refused: <text>`; if it contains
`authentication failed` the client appends `Please check the password.`.

Other opcodes at this point produce `bad response`.

## 4. Screen description (S→C `0x04`)

**[observed]** layout from parser `0x1402C61A0` and consumer `0x140039010`:

```
u16 width
u16 height
u8  code          // observed set {0x10, 0x18, 0x20}; validity: ((code-0x10)&0xE7)==0 && code!=0x28
u8  params[6]     // opaque tile/geometry parameters (three (count, value) pairs)
u8  name_len
u8  name[name_len]
u8  fps
u8  field31
u8  control       // non-zero: the device accepts remote control
```

The client allocates an RGB image of `width × height`, uses `name` for the window
title / "Recent hosts" model column, and greys out the Control button when
`control == 0` ("view only").

## 5. Screen update (S→C `0x05`)

**[observed]** layout from parser `0x1402C5C70`:

```
u16 seq           // echoed in the acknowledgement
u16 frame
u8  flags         // stored as the "quality level"
u16 tile_count
repeated tile_count times:
  u16 x, u16 y, u16 w, u16 h
  u8  kind        // 0..4, values above 4 are a protocol error
  u8  tile_flags
  u32 length      // 0xFFFFFFFF means "until the end of the payload"
  u8  data[length]  // JPEG bitstream
```

Validation performed by the original (and by this rebuild):

* the header must fit (7 bytes);
* every tile header (14 bytes) and its data must fit the payload;
* `kind ≤ 4`; a larger value aborts with `Corrupt screen update`;
* there is **no** screen-bounds test: the blitter skips tiles that fall outside the
  image or that cannot be decoded, so grid-aligned encoders may send padded tiles;
* the original has no tile-count cap; this rebuild only rejects a count that
  cannot possibly fit the payload, and otherwise accepts up to 65535 tiles.

### Tile payload codecs

The description's byte at offset 4 selects the pixel format of the decoded tiles,
and therefore their size in bytes (`format >> 3`):

| description byte | pixel format | bytes per pixel |
|---|---|---|
| `0x10` | RGB565 | 2 |
| `0x18` | RGB888 | 3 |
| `0x20` | RGBA8888 | 4 |

The description's next six bytes (three `u16`) are per-channel packing descriptors
used by the tile-flag swizzle. The tile `kind` then selects the codec, and the
decoded payload must be exactly `w * h * bytesPerPixel` bytes:

| kind | codec |
|---|---|
| 0 | raw pixels, payload length must equal `w*h*bpp` |
| 1 | **LZ4 block** (safe decoder: literal/match token stream) producing `w*h*bpp` |
| 2 | **JPEG**, optionally inside a **Zstandard** frame (magic `28 B5 2F FD`); the inflated data is either raw pixels of `w*h*bpp` or a JPEG |
| 3 | solid colour: one pixel (`bpp` bytes) repeated over `w*h` |
| 4 | 32-bit pixels, `bpp` must be 4, payload length `w*h*4` |

The original decodes each tile into a temporary buffer of `w*h*bpp`, then copies it
into the frame at `(x, y)` using the same pixel format, and only then converts for
display. This rebuild decodes to RGB565/RGB888/RGBA in the same way and converts to
RGB when compositing.

When the tile flag byte is non-zero the original runs a channel swizzle over each
pixel using the three packing descriptors; this rebuild reads the natural channel
order (the flag is zero on the devices seen so far).

Each tile is decoded and copied into the frame at `(x, y)`, clipped to the image;
undecodable tiles are skipped and the frame keeps its previous content. The client
then sends the acknowledgement.

## 6. Acknowledgement (C→S `0x06`)

```
u16 seq
u16 frame
```

**[observed]** the client re-sends the first `u32` of the update header. The
server uses it for pacing.

## 7. Stream setup (C→S `0x07`, `0x08`)

**[observed]** after login the client sends `0x07` with an empty payload, then:

```
0x08 payload:
  u8 max_fps   // clamped to 120 (0x78) by the client
  u8 quality   // 0x1F observed
```

**[inferred]** `max_fps` is the user's "Limit Frame Rate" choice and `quality` a
JPEG quality knob (Device Info shows "Quality level (0 is best)").

## 8. Ping / pong (`0x09`, `0x0A`)

```
i64 timestamp_ms
```

**[observed]** the client pings roughly once per second with its own clock, replies
to server pings by echoing, and computes the round-trip time on the matching pong.

## 9. Client state (C→S `0x0D`)

```
u8 audio_active
u8 0x07
```

**[observed]** sent after login, on audio/control changes and after reconnects.
**[inferred]** the second byte is a fixed tag/bitmask.

## 10. Audio

Stream format (S→C `0x0E`) — **[observed]** validation requires
exactly six payload bytes, `8000 ≤ rate ≤ 384000`, `1 ≤ channels ≤ 8`,
`format ≤ 2`:

```
u32 sample_rate
u8  channels
u8  format      // 0 = PCM 16-bit, 1 = IMA ADPCM, 2 = "lossless"
```

Audio data (S→C `0x0F`) — **[observed]** layout from the parser at
`0x1402c7d50` and the decoder at `0x1402c72d0`:

```
u64 timestamp    // monotonic stream frame position
u16 frame_count  // 1..8192
u8  data[...]    // encoded frames for the current format
```

The original checks the data size before decoding anything. For PCM and IMA
ADPCM it must be exactly the size given below; for the lossless format it must
be at least `3 × channels` and at most `(frame_count × 2 + 3) × channels`.

The audio request (C→S `0x0D`) carries a **format mask** as its second byte:

```
u8 audio_active
u8 format_mask   // 0x01 PCM 16-bit | 0x02 IMA ADPCM | 0x04 lossless
```

Verified against a Force: `0x01` makes it announce format 0 (PCM 16-bit),
`0x02` format 1 (IMA ADPCM), `0x04` format 2 ("lossless"), and the original
sends `0x07` (any format) so the device picks the best one. This client sends
`0x01` and receives an uncompressed 44.1 kHz stereo stream.

Audio status (S→C `0x10`): three consecutive length-prefixed strings, displayed as
format / rate / state in the device-information window.

**PCM 16-bit** (format 0) carries exactly `frame_count × channels × 2` bytes.
The 10-byte timestamp/frame-count header is never audio: an early decoder that
read the whole payload as samples produced two extra frames per packet and a
progressively emptying device buffer.

**IMA ADPCM** (format 1) has a four-byte header per channel followed by a
channel-interleaved nibble stream:

```
per channel: u16 predictor, u8 step_index (0..88), u8 reserved
then: one nibble per channel for frame 1, one per channel for frame 2, ...
```

The first output frame of each channel is the header predictor itself; only
`frame_count - 1` frames are decoded from nibbles. The nibble stream is
`ceil((frame_count - 1) × channels / 2)` bytes. The step table is the standard
IMA table, the index is clamped to `0..88`, nibble bit 3 is the sign and bits
0–2 update the index.

**Lossless** (format 2) is a set of independent per-channel subframes:

```
per channel:
  u8  header    // bit 7 = raw; bits 4..5 = predictor order 0..3;
                // bits 0..3 = Rice parameter
  u16 length    // payload bytes for this channel
  u8  payload[length]
```

`header == 0x80` is raw little-endian int16 samples and requires
`length == frame_count × 2`. Otherwise the first `order` samples are raw int16
predictors. The remaining samples are Rice-coded residuals: the quotient is a
run of **ones** terminated by a zero (the inverse of the usual Rice
convention), followed by `Rice` remainder bits, least significant first. A
quotient of 24 is an escape marker followed by a 21-bit zigzag value.
Predictors are order 1 (`previous`), order 2
(`2*previous - previous2`) and order 3
(`3*(previous - previous2) + previous3`). The consumed bit count must round up
exactly to `length - order*2`.

The payloads in `tests/audio_flac_fixture.h` are real 44.1 kHz stereo captures
from a Force (256, 256, 384 and 384 frames). Decoding them with this layout
matches the original player's samples exactly; the two channels are separate
streams even though older builds duplicated one mono subframe.

## 11. Input events (observed)

Captured from the original with a TCP tap: four builder sites in the binary
(`0x1400365E0`, `0x14003CF80`, `0x14003D4B0`, `0x14003DB10`) and the captured
traffic agree on this layout.

```
u8 count
count x {
  u8  type          // 3 move, 4 left down, 5 left up, 6 wheel,
                    // 7 control state, 8 key down, 9 key up
  u8  buttons       // button: 0 = left, 1/2 = the other buttons
  u16 x             // device pixels (key code for 8/9), little endian
  u16 y             // cursor y, or modifiers for keys
  u16 reserved      // wheel delta for type 6, else 0
}
```

A packet may batch several records. When control is toggled the original sends a
single type-7 record `07 00 00 00 00 00 00 00` (observed at session start and
end). A click is the pair type 4 then type 5 at the same coordinates; moves are
type 3. Wheel records repeat while the wheel is turned (`06 00 <x> <y> <delta>`);
keyboard records are type 8 (down) then 9 (up) with the key code in `x` — the
captured codes (`0x2e`, `0x12`, `0x14`, `0x0e`) are PC scan codes, not ASCII.

## 12. Failures and client messages

Strings reproduced from the original (`0x140414E58`–`0x140415030`) and used by this
rebuild:

| situation | message |
|---|---|
| connect refused/timeout | `Cannot connect to <host>. Check the address and that the remote-screen service is running and not blocked by a firewall.` |
| no greeting within 8 s | `No answer to login` |
| greeting is not `0x01` | `The server did not respond like a remote-screen service` |
| version ≠ 2 | `Incompatible protocol version` |
| login refused | `Refused: <text>` (+ `Please check the password.`) |
| bad server proof | `The server could not prove it knows the password - not connecting` |
| no/invalid description | `No screen description received` / `Bad screen description` |
| invalid update | `Corrupt screen update` |
| socket closed | `Connection lost` / `Server closed the connection: <reason>` |

Timeouts: 8 000 ms on each handshake step (`0x1F40`); the first connection attempt
is retried once (~2 s) before an error is reported, matching the 1.5.0 changelog.
