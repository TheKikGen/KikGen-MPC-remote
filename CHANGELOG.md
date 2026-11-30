# Changelog

## 1.0.0 — first public release

First complete, framework-free build of the viewer, published as
`kikgen-mpc-remote`.

### Platforms
* **Linux** (X11 + ALSA) and **Windows** (Win32 + WASAPI, cross-compiled with
  MinGW-w64) are the reference builds.
* **macOS** (Cocoa + CoreAudio `AudioQueue`) is new: the bundle builds in CI on
  `macos-14`, with a native window, layer-backed pixel presentation, AppKit
  events and native full screen. Real-device use on macOS has not been reported
  yet.
* CMake presets (`linux`, `windows-mingw`, `macos`) and one build script per
  platform in `tools/`.

### Protocol and media
* Remote-screen protocol v2: greeting with version check, mutual HMAC-SHA256
  authentication bound to the server challenge, screen description, tile updates
  with acknowledgements, ping/RTT, audio format and payloads, refusal/close
  reasons.
* Tile decoding for RGB565, RGB888 and 32-bit **BGRA** payloads, in raw, LZ4,
  JPEG, Zstandard-wrapped JPEG and solid-colour forms, with the same clipping and
  skip rules as the original blitter.
* 32-bit tiles are read as B,G,R,A (Windows DIB order) — reading them as RGBA
  swapped red and blue on every saturated colour.
* Audio playback: PCM 16-bit and IMA ADPCM, volume, peak metering.
* QuickTime `.mov` recording (Motion JPEG + PCM) and PNG screenshots.

### Interface
* Toolbar (host with recent-host drop-down, port, password, Connect/Disconnect,
  Control, Scale, Full, Setup, `?`, PNG, REC, AUD), `File` and `View` menus,
  status bar with `fps / kbit/s / Q / RTT / CONTROL`, audio level meter,
  Settings / Device Information / About panels, keyboard shortcuts, full screen.
* Options that are switched on are filled with the accent colour; the audio meter
  doubles as a volume control (mouse wheel).
* Branded "no connection" screen: diagonal `The KikGen Labs` watermark and a
  badge, shown before connecting, while connecting and after disconnecting.

### Rendering
* Own ARGB software canvas: rounded shapes with analytic edge coverage, and text
  from an embedded TrueType font rasterised by stb_truetype with glyph caching,
  kerning, UTF-8, sub-pixel positioning in both axes and gamma-correct blending.
* The platform UI font (Verdana/Tahoma) is used when the system provides it,
  otherwise the embedded DejaVuSans; text size matches the original's 15 px.
* Glyphs of a run share one baseline phase and their offsets are rounded, and
  small sizes use whole-pixel origins, which removes the uneven "wave" between
  letters; small sizes are supersampled 2x with a mild contrast gamma so stems
  stay crisp.

### Engineering
* Zero third-party UI framework, no OpenGL, no GPU requirement.
* Eight test suites plus an end-to-end run against the bundled mock server.
* Linux and Windows (MinGW-w64 cross-compilation) builds, reproducible packaging
  script with checksums.
