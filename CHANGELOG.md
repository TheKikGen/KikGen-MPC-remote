# Changelog

## 1.2

### Application version
* The window title and the About panel now show the current application
  version, taken from the CMake project version (1.2).

### Audio: exact packets and no dropped lookahead
* **PCM framing fixed.** Every `0x0F` payload begins with an 8-byte stream
  position and a `u16` frame count, then the codec data. PCM now skips all ten
  header bytes and honours the declared frame count. The old two-byte skip
  produced 772 samples for a 384-frame stereo packet instead of 768, adding two
  frames per packet and draining the device buffer.
* **IMA ADPCM and lossless formats now follow the original player.** ADPCM uses
  the per-channel predictor header (the predictor is frame 0) and interleaved
  nibbles. Lossless uses the player's predictive/Rice per-channel subframes,
  including the 21-bit escape; it is no longer reconstructed as a mono FLAC
  frame. The real Force captures in `tests/audio_flac_fixture.h` decode exactly
  as the original does.
* **Resampler lookahead fixed.** The pump was pulling `inputFramesFor(out)` and
  discarding the three overlap frames at every 512-frame block, which added a
  click every 12 ms. The frames consumed by `Resampler::process()` are now
  retained and carried into the next block.
* **Device-rate stage fixed.** When the sink is reopened at the hardware rate,
  the pump is now told that rate instead of the stream rate, so it performs the
  single required rate conversion.
* **Audio lifetime fixes.** The pump is stopped before the sink is destroyed,
  and its start/stop state is safe when audio is toggled quickly.

### Audio output
* **Audio output can be chosen in the settings.** The list comes from the
  platform: ALSA PCM names on Linux (`snd_device_name_hint`), WASAPI render
  endpoints with their friendly names on Windows, the system output on macOS.
  The selection is stored in `audioDevice` and applied immediately, reopening
  the sink.
* **PulseAudio fallback (Linux).** Many systems (WSL, containers) have no ALSA
  card but do run a PulseAudio/PipeWire server; `libpulse-simple` is now opened
  with `dlopen` and used when no ALSA PCM opens, honouring `PULSE_SERVER`.
* **Volume wheel fixed**: the direction was inverted and the status-bar hit area
  is now large enough; the wheel also works over the volume bar in Settings and
  over the output list to scroll it.
* **Diagnostics**: the backend actually used is logged (`audio: opened ALSA
  PCM …` / `audio: opened PulseAudio …`), the first decoded frame is logged, and
  the sink error is shown in the Settings panel instead of failing silently.
* `--trace` now also traces packets in the windowed application (it only worked
  in headless mode).

* **Output sample rate** — the settings panel now offers `follow the stream`,
  44 100, 48 000 and 96 000 Hz, stored in `audioDeviceRate` (the key the original
  uses). When it differs from the stream rate the audio is resampled
  (`core/resampler.h`, linear, drift-free fractional position). The original
  also stores `audioDeviceBufferSize`; that one is exposed too, as
  "Buffer (latency)" (device default, 256, 512, 1024, 2048 or 4096 frames, with
  the resulting latency in ms) and applied to ALSA, PulseAudio, WASAPI and
  CoreAudio.

### Audio: the resampler of the original, in the normal sources
* `src/core/resampler.h` reproduces the resampler the original plays through:
  pull model, 2-pole state-variable low-pass steered by the ratio, linear
  interpolation with a carried sub-sample offset. **Bit-exact when the device
  runs at the stream rate** (ratio 1.0), which is the case Windows now arranges
  through `AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM`.
* The fill level trims the ratio by ±200 ppm outside a 10 % band, replacing the
  frame-splice hack, which is gone.

### Clock drift: the sound no longer degrades over time
* With the samples handed to the OS untouched, nothing followed the device clock
  any more: the ring buffer slowly filled or emptied, and after a minute or two
  the device starved - the reported degradation.
* The pump now watches the fill level and, when it drifts more than a quarter of
  the target, drops or repeats **one frame** (a 20 microsecond splice, at most
  four times a second). That is the timebase correction the original performs
  with its resampler, without putting an interpolator of ours in front of the
  device again.

### Audio quality: nobody converts but the operating system
* After reading how the original works (audio callback + device format
  negotiation), the samples are now passed through untouched: the WASAPI sink
  asks the audio engine to convert (`AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM` +
  `SRC_DEFAULT_QUALITY`), PulseAudio/PipeWire convert on their side and the ALSA
  plug layer does the same. The pump only buffers; it no longer resamples.
* This removes our interpolator from the audible path. It stayed in front of the
  device for two builds and was the cause of the poor and degrading quality.

### Audio quality: one resampling stage, no injected silence
* The pump no longer writes silence when the ring is momentarily short (that
  filled the device queue with gaps and chopped the sound); it simply waits, and
  the device buffer covers the jitter.
* The sink reports the rate the hardware actually runs at. When it differs from
  the requested one (WASAPI shared mode always uses the mix format) the sink is
  reopened at that rate, so the pump is the only place that resamples. Two
  cascaded linear conversions were audibly degrading the treble.
* The drift correction only acts outside a 25 % dead band, in 500 ppm steps,
  instead of following the packet jitter.

### Audio degrading over time
* The device was fed from the network thread: any slow write stalled the socket,
  and a fixed 44.1 kHz to 48 kHz ratio let the two clocks drift until the device
  buffer drained (gaps) or overflowed.
* A dedicated `mpc::AudioPump` now sits between them: the network thread only
  appends to a ring buffer, a thread of its own feeds the device in 256-frame
  steps and keeps it fed with silence when the stream starves. The fill level
  steers the resampling ratio by up to ±0.2 %, so a clock difference between the
  device and the stream is corrected continuously instead of accumulating.

### Crash when toggling audio off and on (Windows)
* The WASAPI sink called `CoInitializeEx`/`CoUninitialize` as a pair, but a
  sink is opened on the network thread and closed from the interface thread:
  the `CoUninitialize` unbalanced the wrong apartment, and the next COM call
  crashed (`0xc0000005`). COM is now initialised once per thread and never torn
  down, which is the documented practice for a long-lived application.
* The crash report wrote `rva=0xlx`: `wsprintfA` has no `%llx`, so the RVA is
  logged as two 32-bit halves.

### Portable files: settings and logs next to the executable
* `RemoteScreenViewer.settings`, `audio.log` and `crash.log` now live in the
  folder of the executable, so a copy of the folder keeps its host, password and
  audio choices. An existing per-user settings file is copied there on first
  run (nothing is lost), and a read-only folder (Program Files) falls back to
  the per-user directory.
* `plat::executableDir()` provides that location on Linux, macOS and Windows.

### Crash reporting
* The Windows build has no console and left nothing behind when it died. It now
  installs an unhandled-exception filter that writes the exception code, the
  faulting address and its RVA (address minus module base) to
  `%APPDATA%\kikgen-mpc-remote\crash.log`, plus the first audio frame written
  to `audio.log`.

### Crashes reported on Windows
* The WASAPI sink stored the mix format and then freed it with `CoTaskMemFree`,
  so the block it kept reading (rate, sample width) was dangling. It is now kept
  until the sink closes.
* The audio sink is now created, closed and written under the same mutex: the
  interface could reset it from the UI thread while the network thread was
  writing into it (clicks on AUD, a rate or buffer change, a disconnect).
* The mix format is validated at open (float, 16, 24 or 32-bit PCM) instead of
  guessing the sample width, which could write past the buffer.

### Audio quality on Windows
* WASAPI shared mode always plays at the **mix format rate** (commonly 48 kHz),
  but the stream is 44.1 kHz: the sink now converts the rate with the same
  fractional resampler used elsewhere, and writes the samples in the mix
  format's own width (16-bit, 24-bit packed, 32-bit integer or float). Before
  this the 44.1 kHz samples were written into a 48 kHz stream, which played at
  the wrong speed and starved the buffer.
* ALSA negotiates a rate with `snd_pcm_hw_params_set_rate_near`; when the device
  picks a different one the sink resamples as well instead of playing the wrong
  speed.

### Enabling audio from the toolbar
* Clicking **AUD** refused to start playback when no audio format had been
  announced yet, which is the normal state after connecting: the app showed
  "The device is not sharing audio". The format is only announced once the
  device has been asked for its audio, so the guard is gone; the app now asks,
  shows "Asking the device for its audio...", and switches to "Playing the
  device's audio" when the format arrives (with a timeout message if the device
  stays silent).
* The audio request is retried every 2 s (up to four times) while no format has
  been announced: a request sent during login can be dropped by the device.
* Audio diagnostics go to `audio.log` next to the settings file (for example
  `%APPDATA%\kikgen-mpc-remote\audio.log` on Windows, which has no console):
  every toggle, the announced format, the sink that was opened and any error.
* WASAPI: an already initialised COM apartment (`RPC_E_CHANGED_MODE`) is no
  longer a failure, the buffer-alignment retry (`AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED`)
  is handled, `Start()` is checked, and a stalled device can no longer block the
  network thread. Device enumeration only shuts down the apartment it created.

### Audio works: the client now asks for PCM
* The second byte of the audio request (`0x0D`) is a **format mask**, not a
  constant: `0x01` PCM 16-bit, `0x02` IMA ADPCM, `0x04` "lossless". The original
  sends `0x07` and lets the device choose the FLAC stream; this client sends
  `0x01` and receives plain PCM, which decodes exactly.
* PCM payloads carry a **2-byte counter** before the interleaved samples; the
  decoder now skips it (it was being played as audio, which produced garbage).
* The audio level shown in the panel and the status bar is the last measured
  peak instead of the counter reset to -100 dB.

### Lossless audio (format 2)
* The device streams **mono FLAC subframes** behind a 12-byte packet header; the
  client rebuilds the frame (FLAC marker, STREAMINFO, header and CRCs) and
  decodes it with the vendored `dr_flac` (public domain), then duplicates the
  mono samples to the announced channel count. All three announced formats
  (PCM16, IMA ADPCM, Lossless) now play.
* The device info panel shows the announced audio format instead of always
  "PCM 16-bit".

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
