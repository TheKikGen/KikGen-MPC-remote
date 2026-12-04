# kikgen-mpc-remote

A cross-platform viewer (Linux, Windows, macOS) for the **remote-screen service**
of MPC / Force hardware: it shows the device's screen, plays its audio and can
send mouse and keyboard events back to it.

This is an independent, clean-room implementation in plain C++17 of [`InMusic mpc-remote-screen`](https://github.com/inmusic-software/mpc-remote-screen). It contains no
code from the original application and uses **no UI framework**: the interface is
drawn on an ARGB software canvas, with text rasterised from an embedded TrueType
font. Networking, audio, video decoding and file formats use the operating system
APIs plus a few small single-header libraries (see
[THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md)).

<img width="1163" height="747" alt="image" src="https://github.com/user-attachments/assets/39262d02-1b26-4b3d-80e8-b5dc6a318bf1" />


## Features

| Area | What you get |
|---|---|
| Protocol | remote-screen **v2** over TCP (default port 7447): greeting and version check, mutual **HMAC-SHA256** authentication (iteration-derived key, server challenge), screen description, tile updates with acknowledgements, ping/RTT, audio format and data, refusal/close reasons |
| Video | 16-bit / 24-bit / 32-bit tiles, raw / LZ4 / JPEG / Zstandard-wrapped / solid-colour, fit-to-window or 1:1 with panning, letterboxing, frame-rate statistics |
| Remote control | mouse move, left/right buttons, wheel, keyboard scan codes and text input, "show mouse presses" overlay |
| Audio | PCM 16-bit and IMA ADPCM playback through the output chosen in Settings (ALSA or PulseAudio/PipeWire on Linux, WASAPI on Windows, CoreAudio on macOS), volume, peak level meter |
| Capture | PNG screenshots and QuickTime `.mov` recording (Motion JPEG video + PCM audio) straight to the desktop |
| Interface | toolbar, status bar, Settings / Device Information / About panels, `File` and `View` menus, recent-host drop-down, keyboard shortcuts, full screen, branded "no connection" screen |
| Persistence | INI settings with the original key names, recent hosts with device model/serial/firmware; the password is never stored |
| Quality | 8 unit/integration suites plus an end-to-end test against a mock server, no OpenGL, no GPU requirement |

## Screenshots
<img width="1158" height="749" alt="image" src="https://github.com/user-attachments/assets/27a6d801-c158-4a81-bc2d-f072125f865d" />
<img width="1162" height="751" alt="image" src="https://github.com/user-attachments/assets/76e47008-57cb-4e91-9daf-cec80c8c76eb" />
<img width="1164" height="755" alt="image" src="https://github.com/user-attachments/assets/47f49117-ee61-4b56-be3f-47598425afb2" />



## Supported platforms

| Platform | Window | Audio | Status |
|---|---|---|---|
| Linux (X11) | own X11 backend | ALSA | built and tested continuously |
| Windows 10/11 (x64) | Win32 | WASAPI | cross-compiled with MinGW-w64, statically linked |
| macOS 11+ | Cocoa (AppKit) | CoreAudio `AudioQueue` | builds as a `.app` bundle; Cocoa/CoreAudio backends are new, see [Limitations](#limitations) |

## Requirements

* C++17 compiler and CMake ≥ 3.16
* **Linux** — X11 development files, ALSA development files (audio is optional,
  the build succeeds without them), pthreads
* **Windows** — MinGW-w64 (cross-compilation works from Linux) or MSVC; no
  external runtime beyond the system DLLs
* **macOS** — Xcode command line tools; the bundle links Cocoa, CoreGraphics and
  AudioToolbox

Everything else is vendored: `third_party/stb` (public domain single-header
libraries) and a decoder-only subset of `third_party/zstd`.

## Build

Each platform has a script and a CMake preset; both do the same thing.

| Target | Script | Preset | Output |
|---|---|---|---|
| Linux | `tools/build-linux.sh [Debug\|Release]` | `cmake --preset linux` | `build/linux/src/app/kikgen-mpc-remote` |
| Windows (cross, MinGW-w64) | `tools/build-windows.sh` | `cmake --preset windows-mingw` | `build/windows-mingw/src/app/kikgen-mpc-remote.exe` |
| Windows (MSVC) | — | — | `cmake -S . -B build -A x64` then build `Release` |
| macOS | `tools/build-macos.sh` | `cmake --preset macos` | `build/macos/src/app/kikgen-mpc-remote.app` |

Manual equivalent:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

Options: `-DMPC_BUILD_APP=OFF` (library and tests only),
`-DMPC_BUILD_TESTS=OFF` (skip the test targets), `-DCMAKE_OSX_DEPLOYMENT_TARGET`
(macOS minimum, default 11.0).  The test suite and the end-to-end test run on
Linux and macOS; the Windows build is verified by the binary it produces.

## Where the settings and logs live

`RemoteScreenViewer.settings`, `audio.log` and `crash.log` are written **next to
the executable**, so the application is portable: copy the folder and it keeps
its host, password and audio choices. An existing per-user file is moved there
on first run, and when the folder is read-only (for example under Program
Files) the per-user directory is used instead (`~/.config/kikgen-mpc-remote`,
`%APPDATA%\kikgen-mpc-remote`, `~/Library/Application Support/kikgen-mpc-remote`).
Set `MPC_SETTINGS_PATH` to force a specific file.

## Run

```sh
# Linux
./build/linux/src/app/kikgen-mpc-remote --host 192.168.1.50 --password secret --connect

# Windows
build\windows-mingw\src\app\kikgen-mpc-remote.exe --host 192.168.1.50 --password secret --connect

# macOS
open build/macos/src/app/kikgen-mpc-remote.app --args --host 192.168.1.50 --password secret --connect
```

Without `--connect` the window opens on the connection panel: type the device
address, the port and the password, tick *Control* if you want to send input, and
press *Connect*.

```text
--host HOST          device address (default: last used)
--port PORT          TCP port (default: 7447)
--password PASS      device password (also REMOTE_SCREEN_PASSWORD)
--control            enable remote control at start
--audio              start with the device audio enabled
--connect            connect immediately
--trace              hex-dump every packet on stderr
--probe              connect, print the greeting and a few packets, exit
--ui-snapshot PATH   render the interface offscreen to PATH and exit
--ui-size WxH        offscreen size (default 1180x760)
--headless           run without a window (automation)
--frames N           headless: stop after N frames
--timeout MS         headless: overall timeout
--screenshot PATH    headless: save the last frame as PNG
--record PATH        headless: record the received frames to .mov
--help               usage
```

### Keyboard shortcuts

| Key | Action |
|---|---|
| `F11` | full screen |
| `F12` | remote control on/off |
| `Esc` | close the panel / leave full screen |
| `P` | screenshot |
| `Ctrl+R` | start/stop recording |
| `Ctrl+,` | settings |
| `Enter` | connect from a toolbar field |

### Try it without a device

```sh
./build/linux/mock_server --fps 20 &
./build/linux/src/app/kikgen-mpc-remote --host 127.0.0.1 --port <printed port> --password secret --connect
```

`mock_server` serves a synthetic screen and audio and implements the same
handshake, so every feature can be exercised locally.

## Tests

```sh
ctest --test-dir build/linux --output-on-failure
```

Eight suites cover the crypto primitives, the wire parser, tile decoding,
settings, the text model, audio codecs and an end-to-end run of the viewer
against `mock_server` (which also validates the recorded `.mov`).

## Packaging

`tools/package.sh` builds both platforms, runs the tests and produces
`dist/` with the archives, checksums and documentation:

```sh
bash tools/package.sh
```

## Working agreement

`AGENTS.md` records the rules for this repository: no `git push` without the
owner's authorisation, the clean-room constraints (no UI framework, vendored
single-header libraries only), English repository content, and the read-only
status of the analysis folder.

## Repository layout

```text
src/core      protocol, client, image decoding, audio codecs, MOV muxer, settings, crypto
src/platform  window, socket, thread, audio sink (X11/ALSA and Win32/WASAPI backends)
src/app       the viewer: application state, layout and drawing, software canvas, text engine
tests/        unit and integration suites plus the mock server
tools/        per-platform build scripts, packaging, end-to-end test, TCP tap, mock server
third_party/  vendored single-header libraries and the zstd decoder subset
docs/         protocol specification, design notes, screenshots
AGENTS.md     working agreement (push policy, clean-room rules, conventions)
```

## Documentation

* [`docs/PROTOCOL.md`](docs/PROTOCOL.md) — the reconstructed wire protocol, with
  what is observed, what is inferred and what is assumed.
* [`docs/DESIGN.md`](docs/DESIGN.md) — architecture, threading, the rendering
  pipeline and the verification strategy.

## Limitations

* The protocol was reconstructed by network analysis; behaviour that could
  not be observed is documented as an assumption in `docs/PROTOCOL.md`
  (notably the IMA ADPCM block layout).
* The stream is **not encrypted**: anyone on the network path can see the screen,
  the audio and the input. Authentication protects access, not confidentiality.
* **Audio output** is selectable in the settings panel, together with the output
  sample rate and the buffer size (latency). On Linux the list holds
  the ALSA PCMs, and PulseAudio/PipeWire is used automatically (through
  `libpulse-simple`, loaded at run time) when no ALSA device can be opened — the
  usual situation in WSL or in a container. `PULSE_SERVER` is honoured.
* All three announced audio formats are decoded: PCM16 (0), IMA ADPCM (1) and
  "Lossless" (2), which is mono FLAC subframes behind a 12-byte packet header.
  The frame is rebuilt and decoded with the vendored `dr_flac`, and the mono
  samples are duplicated to the announced two channels (`docs/PROTOCOL.md`).
* UDP is not used and no audio/video synchronisation is attempted.
* The **macOS** window (Cocoa) and audio (CoreAudio) backends are new and less
  exercised than the Linux and Windows ones: the CI job builds the bundle and
  runs the tests on `macos-14`, but real-device use on macOS is still to be
  reported. Text input on macOS relies on the keyboard layout reported by AppKit.

## Licence

The rebuild is released under the MIT licence (see [LICENSE](LICENSE)).
Vendored components keep their own licences, listed in
[THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md). The original application this
work interoperates with is not distributed here and is covered by its own EULA.
