# Design — clean-room native rebuild

## Why a rebuild at all

The original is a native C++ application built on a cross-platform UI framework, shipped as a
6 MB signed Windows executable. Its behaviour was recovered by static analysis of
the shipped binary (strings, RTTI, imports, decompiled procedures); this tree
reimplements the same product with plain C++17 and the operating system APIs, so
the wire protocol, the media pipeline and the data formats stay identical while
the code carries no third-party UI framework.

The framework contributes three things the rebuild has to replace:

| Framework role | Replacement here |
|---|---|
| windowing, widgets, look-and-feel, font | X11 / Win32 window + own ARGB canvas, own widgets, embedded DejaVuSans via stb_truetype |
| audio device I/O | ALSA (`snd_pcm`) / WASAPI shared mode |
| threads, sockets, files, properties | `plat::Thread`, `plat::Socket`, POSIX/Win32 paths, INI writer |
| image codecs | stb_image / stb_image_write (public domain) |
| QuickTime writer (`VideoRecorder`) | own MOV muxer (`core/mov_recorder.cpp`) |

## Component map

Original class probes are given as the addresses observed in the binary.

| Original | Rebuild | Responsibility |
|---|---|---|
| `ScreenConnection` (`0x140035E00`, thread `0x1400373C0`) | `mpc::ScreenClient` (`core/client.cpp`) | socket, handshake, message loop, callbacks |
| protocol helpers (`0x1402C5320`…`0x1402C61A0`) | `mpc::encodePacket` / `decodePacket` / parsers (`core/protocol.cpp`) | framing and message layouts |
| SHA-256 / HMAC / KDF (`0x1402C7EA0`, `0x1402C86B0`) | `core/sha256.cpp` | authentication primitives |
| `MainComponent` (`0x140026040`) | `ui::ViewerApp` (`app/viewer_app.cpp`) | state, toolbar, panels, actions |
| `ScreenView` / image blit (`0x140039470`) | `mpc::FrameBuffer` (`core/image.cpp`) | tile compositing, scaling, PNG |
| `VideoRecorder` (`0x140040060`…) | `mpc::MovRecorder` (`core/mov_recorder.cpp`) | QuickTime muxing |
| `AudioPlayer` + `AudioReceiver` | `mpc::AudioDecoder` + `plat::AudioSink` | PCM/ADPCM decode, device output, metering |
| `PropertiesFile` settings | `mpc::Settings` (`core/settings.cpp`) | same keys, INI format |
| `ViewerLookAndFeel` | `app/canvas.cpp` + `app/theme.h` (`ViewerApp` draws every panel) | dark palette, rounded panels, antialiased text |
| `TextEditor` | `app/text_edit.h` + `ViewerApp::drawField` | caret, hit-testing, scrolling, masking |

## UI layer (own canvas, own text engine)

The shipped front-end is `ui::ViewerApp` drawing onto `ui::Canvas`, a small ARGB
software surface.  No framework, no OpenGL.

* **Shapes** — rectangles, rounded rectangles, circles, lines and convex polygons
  are rasterised with analytic edge coverage (`Canvas::fillConvexPoly`,
  `fillRoundRect`, `line`), so corners and 1 px borders stay smooth.
* **Text** — the original uses the platform's default UI font, so the renderer
  first tries to load the system file (Verdana/Tahoma on Windows, the msttcore
  paths on Linux) and falls back to the DejaVuSans compiled into the binary
  (`ui_font_data.c`, 757 kB).  Glyphs are rasterised on demand by stb_truetype
  and cached per (pixel size, code point, quarter-pixel X offset, quarter-pixel
  Y phase); advances include kerning and UTF-8 text is supported.  The
  horizontal **and vertical** sub-pixel phases are baked into the bitmap and the
  glyph offsets are rounded, so all letters of a run share one baseline; below
  17 px the pen origins are rounded to whole pixels (the original's integer font
  metrics).  Small sizes are rasterised at 2x and box-filtered down **in linear
  light** with a 1.1 contrast gamma: 4x looked washed out, 1x left the stems
  uneven, 2x is the balance that keeps 14-15 px text crisp.
  The caller keeps the historical `scale` parameter (1.0 = 9 px), which is
  mapped to an integer pixel size, so the default UI font lands on the 15 px
  the original uses.
* **Blending** — coverage blending happens in **linear light**: sRGB values are
  converted with lookup tables, mixed, then re-encoded.  Blending directly in
  sRGB (what the previous build did) makes antialiased edges look dark and
  dirty, especially on small text.
* **Layout** — `ViewerApp::layoutFor` computes the same rectangles as the
  original toolbar/status/video/panels; active options are filled with the
  accent colour, disabled ones use the dim palette.
* **Pixel formats** — the screen description gives the tile format: `0x10`
  RGB565, `0x18` RGB888 and `0x20` 32-bit.  The device sends 32-bit tiles as
  **BGRA** (Windows DIB order) while JPEG tiles decode to RGB, so the JPEG path
  is expanded to BGRA as well and the blitter converts BGRA to the canvas' RGB
  in one place.  Reading 32-bit tiles as RGBA swaps red and blue, which is
  visible immediately on any saturated colour.
* **No-connection screen** — `Canvas::fillWatermark` rasterises the text once into
  a coverage bitmap and tiles it with a rotation shader over the video area, with
  a one-row stagger and a cached background so it costs nothing per frame.  The
  "No connection" badge sits on top; disconnecting clears the frame buffer so the
  watermark returns.
* **Offscreen rendering** — `kikgen-mpc-remote --ui-snapshot out.png [--ui-size WxH]`
  renders the real interface once, without a window, which is what the packaged
  smoke test and the documentation screenshots use.

## Audio path

`AudioDecoder` turns a payload into interleaved int16 samples; the application
applies the volume, then `mpc::AudioPump` owns everything that touches the
device:

```
network thread ──push──▶ ring buffer ──▶ pump thread ──resample──▶ AudioSink
```

The pump keeps the lookahead frames across calls. `Resampler::process()` needs
three frames beyond the consumed block to interpolate the last sample; the pump
retains the frames returned by `consumedFrames()` and prepends them to the next
block. Dropping that overlap sounds like a click every 512 frames.

When the sink accepts the stream rate (Windows through
`AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM`, PulseAudio/PipeWire, or the ALSA plug
layer), the ratio is exactly 1 and the decoded samples pass untouched. If the
device insists on another rate, the sink is reopened at that rate and the pump
is the single resampling stage. A slow clock difference trims the ratio by
±200 ppm outside a 10 % fill band, so the ring cannot drift over minutes. The
sink never blocks the socket path.

## Platform backends

| Platform | Window | Audio |
|---|---|---|
| Linux | `platform_x11.cpp` — Xlib window, XPutImage of the ARGB buffer, XKB-free key mapping | `platform_alsa.cpp` — `snd_pcm` blocking writes |
| Windows | `platform_win32.cpp` — Win32 window + GDI blit | WASAPI shared-mode renderer |
| macOS | `platform_cocoa.mm` — `NSWindow`/`NSView` layer-backed with a `CGImage` of the canvas, AppKit events converted to the toolkit queue, native full screen | `platform_coreaudio.cpp` — `AudioQueue` with four small PCM buffers |

All three share `platform_posix.cpp` (or the Win32 equivalent) for time, threads,
sockets and paths; the configuration directory is `~/.config/kikgen-mpc-remote`,
`%APPDATA%\kikgen-mpc-remote` and `~/Library/Application Support/kikgen-mpc-remote`
respectively.  The window interface is ten methods, so a new backend is a single
file.

## Threading model

```
UI thread                        client thread                 audio thread
---------                        -------------                 ------------
poll window events               socket + handshake            AudioPump -> AudioSink
  |                                |                             ^
  |  mutex(pending state)          |  callbacks (onAudio/...)     |
  v                                v                             |
ViewerApp state  <------------->  ViewerApp (recursive mutex)      |
  |                                |                             |
  +-- render canvas                +-- FrameBuffer::apply         |
  +-- present to window            +-- AudioDecoder -> ring ------+
                                   +-- MovRecorder (recording)
```

* The client thread owns the socket; all out-of-band sends (control state, input)
  go through a mutex-protected `sendAll`.
* `ViewerApp` guards its state with a recursive mutex, so callbacks and the render
  pass can lock without ordering tricks.
* `FrameBuffer` keeps its own mutex so the renderer can copy a frame while the
  next update is being parsed (short critical section, full-frame copy).
* Audio is decoded on the client thread, but only pushed into the pump's ring.
  The pump thread owns the sink; blocking device writes pace it.

## Data flow

1. `--host/--port/--password` (or saved settings) → `ClientConfig`.
2. Handshake: greeting → login (nonce + HMAC) → server proof check → description.
3. Description resizes the `FrameBuffer` and records the device in "Recent hosts".
4. Each `0x05` update: JPEG tiles decoded and blitted → `onUpdate` → ack `0x06`.
   If recording, the composed frame is JPEG-encoded into the MOV muxer.
5. `0x0E/0x0F`: audio format then payloads → exact decode of the timestamp,
   frame count and PCM/ADPCM/lossless data → volume → pump ring → resampled
   device-rate playback → meter and (when recording) PCM chunks into the MOV
   track.
6. Render pass: fit or 1:1 with pan, toolbar, status bar, panels; `present()`.

## Verification strategy

* **Crypto**: RFC 4231 HMAC vectors and Python-generated PBKDF2-SHA256 vectors, so
  the authentication code is checked against an independent implementation.
* **Protocol**: every encoder is round-tripped through the matching parser, with
  malformed/truncated/oversized inputs rejected.
* **Integration**: a `mock::Server` implements the same specification; the real
  client (real sockets, real threads) must connect, receive frames, send acks,
  exchange pings and audio, and reproduce every error message. This is the
  strongest evidence short of a real MPC: it proves the client and the written
  spec agree, not that the spec matches the device firmware.
* **Media**: PNG dimensions checked from the file header, MOV validated by
  `ffprobe` (codecs, dimensions, duration), JPEG round-trip error bounded.
* **Audio**: PCM, IMA ADPCM and lossless decoding are compared with the original
  player's decoder and with real Force payloads; the streaming resampler is
  tested across block boundaries so the interpolation overlap is retained.
* **End-to-end**: `tools/e2e.sh` runs the mock server and the headless viewer and
  asserts a 320-px PNG plus an `mjpeg`/`pcm_s16le` MOV.
* **GUI**: rendered under Xvfb, driven with `xdotool` (clicks, typing, Home/End,
  Backspace/Delete, Tab, Escape) and captured with `ffmpeg -f x11grab`; typing
  between characters, caret placement by click and scrolling were checked on the
  real window.
* **Drawing quality**: every shape (rounded panels, circles, lines, glyph quads)
  is rasterised with analytic coverage instead of hard pixel steps; the remote
  image is bilinearly enlarged and area-averaged when shrunk (verified with a
  1080p source on a 1180 px window).

## Assumptions and residual unknowns

1. **Input wire format** — the original never sends pointer/keyboard events through
   any of the recovered opcodes, so `0x0C` is this rebuild's own encoding.
2. **HMAC label/nonce order** — label-first is assumed; a reversed order is
   compatible with the sizes observed.
3. **PBKDF2 vs raw iterated HMAC** — 10 000 iterations and the label are observed;
   the exact PRF construction is inferred.
4. **`0x08` semantics** — the two bytes are read as fps cap and quality level;
   confirmed only by the UI wording around them.
5. **Windows runtime** — cross-compiled and link-checked, never executed here.

## Roadmap

* Capture a session against a real MPC and diff it against the mock server; the
  recorded bytes would settle (1)–(6) immediately.
* If the input format is recovered, swap `protocol::encodeInput*` — the rest of the
  UI already funnels every event through those helpers.
* Optional: Direct2D presentation on Windows (the GDI blit is the only bottleneck
  for large screens), and a small preferences dialog for the audio device list.
