#!/usr/bin/env bash
# Builds the distributable directory: dist/
#
#   dist/kikgen-mpc-remote-<version>-linux-x86_64/   (binary, docs, mock server)
#   dist/kikgen-mpc-remote-<version>-win64/          (GUI executable, docs)
#   dist/kikgen-mpc-remote-<version>-<platform>.tar.gz / .zip
#   dist/SHA256SUMS, dist/RELEASE-NOTES.md, dist/README.md
#
# Requires: cmake, a C++17 compiler, X11 + ALSA headers, MinGW-w64 for Windows.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

VERSION="1.0.0"
PLATFORM_LINUX="linux-x86_64"
PLATFORM_WIN="win64"
DIST="$ROOT/dist"
STAGE_LINUX="$DIST/kikgen-mpc-remote-$VERSION-$PLATFORM_LINUX"
STAGE_WIN="$DIST/kikgen-mpc-remote-$VERSION-$PLATFORM_WIN"
LINUX_BUILD="$ROOT/build-dist-linux"
WIN_BUILD="$ROOT/build-dist-win"

say() { printf '\n== %s\n' "$*"; }

# ---------------------------------------------------------------- clean up
say "cleaning dist/"
rm -rf "$DIST"
mkdir -p "$DIST"

# ------------------------------------------------------------------ Linux
say "configuring Linux release build"
cmake -S "$ROOT" -B "$LINUX_BUILD" \
  -DCMAKE_BUILD_TYPE=Release \
  -DMPC_BUILD_TESTS=ON \
  -DCMAKE_CXX_FLAGS_RELEASE="-O2 -DNDEBUG" \
  -DCMAKE_EXE_LINKER_FLAGS="-static-libstdc++ -static-libgcc" >/dev/null

say "building Linux"
cmake --build "$LINUX_BUILD" -j"$(nproc)" >/dev/null

say "running the test suite"
(cd "$LINUX_BUILD" && ctest --output-on-failure | tee "$DIST/.ctest.log" >/dev/null)
grep -q "100% tests passed" "$DIST/.ctest.log" || { echo "tests failed"; cat "$DIST/.ctest.log"; exit 1; }
TEST_SUMMARY="$(grep -E 'tests passed' "$DIST/.ctest.log" | tail -1 | sed 's/^ *//')"

# ------------------------------------------------------------------ Windows
HAVE_MINGW=0
if command -v x86_64-w64-mingw32-g++ >/dev/null 2>&1; then
  HAVE_MINGW=1
  say "configuring Windows cross-build"
  cmake -S "$ROOT" -B "$WIN_BUILD" \
    -DCMAKE_TOOLCHAIN_FILE="$ROOT/toolchain-mingw64.cmake" \
    -DMPC_BUILD_TESTS=OFF \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_CXX_FLAGS_RELEASE="-O2 -DNDEBUG" \
    -DCMAKE_EXE_LINKER_FLAGS="-static -static-libgcc -static-libstdc++" >/dev/null
  say "building Windows"
  cmake --build "$WIN_BUILD" -j"$(nproc)" >/dev/null
else
  echo "warning: MinGW-w64 not found, skipping the Windows package" >&2
fi

# -------------------------------------------------------------- assemble
say "assembling packages"

copy_docs() {  # $1 = destination root
  mkdir -p "$1/docs/images"
  cat > "$1/README.md" <<'PKGREADME'
# kikgen-mpc-remote 1.0.0 — clean-room native rebuild

Connects to the remote-screen service of an MPC over TCP (default port 7447,
protocol v2), shows its screen, plays its audio and can send remote control.

## Run

Linux:

    ./bin/kikgen-mpc-remote --host 192.168.1.50 --password secret --connect
    ./bin/kikgen-mpc-remote --help

Windows:

    bin\kikgen-mpc-remote.exe --host 192.168.1.50 --password secret --connect

Without `--connect` the viewer opens its connection panel: enter the device,
the port and the password, tick *Control* to send mouse and keyboard events to
the device, then press *Connect*.

Settings are stored per user (`~/.config/kikgen-mpc-remote/` on Linux,
`%APPDATA%\kikgen-mpc-remote\` on Windows) and never contain the password.

The interface is drawn by the program itself: an ARGB software canvas, own
rounded/antialiased shapes and an embedded DejaVuSans rendered through
stb_truetype with sub-pixel positioning and gamma-correct blending.  No
framework, no OpenGL.  `--ui-snapshot PATH` renders the interface
offscreen, which is handy to check a build without a display.

## Contents

| path | contents |
|---|---|
| `bin/` | the viewer executable |
| `docs/` | protocol specification, design, screenshots, build notes |
| `extras/` | `mock_server` (Linux only): serves a synthetic screen/audio to try the viewer without an MPC |
| `VERSION`, `BUILD-INFO.txt` | build identity, dependency list, test summary |
| `NOTICE.md`, `THIRD-PARTY-NOTICES.md` | provenance and third-party licences |

## Try it without a device (Linux)

    ./extras/mock_server --fps 20 &
    ./bin/kikgen-mpc-remote --host 127.0.0.1 --port <printed port> --password secret --connect

## Documentation

* `docs/PROTOCOL.md` — the reconstructed wire protocol, with what is observed,
  inferred and assumed.
* `docs/DESIGN.md` — architecture, threading, verification strategy, limits.
* `DEVELOPMENT.md` — building from source on Linux, Windows and macOS.
* `RELEASE-NOTES.md` — features and known limitations of this build (the repository CHANGELOG).
PKGREADME
  cp "$ROOT/docs/PROTOCOL.md" "$1/docs/PROTOCOL.md"
  cp "$ROOT/docs/DESIGN.md" "$1/docs/DESIGN.md"
  sed 's|\[`\.\./CARTOGRAPHIE\.md`\](\.\./CARTOGRAPHIE\.md)|the original executable|' \
      "$ROOT/README.md" > "$1/DEVELOPMENT.md"
  cp "$ROOT/CHANGELOG.md" "$1/RELEASE-NOTES.md"
  cp "$ROOT"/docs/images/*.png "$1/docs/images/" 2>/dev/null || true
  cat > "$1/VERSION" <<EOF
name: kikgen-mpc-remote
version: $VERSION
protocol: remote-screen v2 (default TCP port 7447)
kind: clean-room reimplementation (no UI framework)
EOF
  cat > "$1/NOTICE.md" <<'EOF'
# Notice

This bundle is a clean-room reimplementation of the MPC remote-screen viewer
behaviour. It contains no code from the original application and no UI framework code.

The vendored stb headers (image decode/encode, easy font) are public domain.

No license is granted for this rebuild by the packaging itself: whoever
distributes these binaries is responsible for attaching the licence of their
choice (a permissive licence such as MIT is typical for this kind of code).
EOF
  cat > "$1/THIRD-PARTY-NOTICES.md" <<'EOF'
# Third-party notices

| Component | Version | Licence | Use |
|---|---|---|---|
| stb_image | 2.34 | public domain (MIT alternative) | JPEG/PNG decoding |
| stb_image_write | 1.16 | public domain (MIT alternative) | PNG screenshots, MJPEG frames |
| stb_truetype | 1.28 | public domain | TrueType text rasterisation |
| zstd (decoder only) | 1.5.5 | BSD-3-Clause | Zstandard-compressed screen tiles |

Sources: https://github.com/nothings/stb (unmodified),
https://github.com/facebook/zstd (files under `third_party/zstd/lib`, unmodified).

On Linux the binary links dynamically against the system X11 and ALSA
libraries; on Windows it links only against the Windows system DLLs
(GDI32, USER32, SHELL32, WS2_32, ole32, KERNEL32).
EOF
}

# Linux package
mkdir -p "$STAGE_LINUX/bin" "$STAGE_LINUX/extras"
cp "$LINUX_BUILD/src/app/kikgen-mpc-remote" "$STAGE_LINUX/bin/kikgen-mpc-remote"
cp "$LINUX_BUILD/mock_server" "$STAGE_LINUX/extras/mock_server"
strip "$STAGE_LINUX/bin/kikgen-mpc-remote" "$STAGE_LINUX/extras/mock_server" 2>/dev/null || true
copy_docs "$STAGE_LINUX"

# Windows package
if [ "$HAVE_MINGW" = 1 ]; then
  mkdir -p "$STAGE_WIN/bin"
  cp "$WIN_BUILD/src/app/kikgen-mpc-remote.exe" "$STAGE_WIN/bin/kikgen-mpc-remote.exe"
  x86_64-w64-mingw32-strip "$STAGE_WIN/bin/kikgen-mpc-remote.exe" 2>/dev/null || true
  copy_docs "$STAGE_WIN"
  # Self-containment check: no MinGW runtime DLL may be required.
  if x86_64-w64-mingw32-objdump -p "$STAGE_WIN/bin/kikgen-mpc-remote.exe" \
       | grep -qiE 'libgcc|libstdc\+\+|libwinpthread'; then
    echo "error: Windows binary still depends on the MinGW runtime" >&2
    exit 1
  fi
fi

# ------------------------------------------------------------- build info
say "writing build information"
{
  echo "kikgen-mpc-remote $VERSION"
  echo "built: $(date -u '+%Y-%m-%d %H:%M:%S UTC')"
  echo "host: $(uname -srm)"
  echo "compiler: $(c++ --version | head -1)"
  if [ "$HAVE_MINGW" = 1 ]; then
    echo "cross compiler: $(x86_64-w64-mingw32-g++ --version | head -1)"
  fi
  echo "tests: $TEST_SUMMARY"
  echo
  echo "linux binary sha256: $(sha256sum "$STAGE_LINUX/bin/kikgen-mpc-remote" | cut -d' ' -f1)"
  ldd "$STAGE_LINUX/bin/kikgen-mpc-remote" | sed 's/^/  dep: /'
  if [ "$HAVE_MINGW" = 1 ]; then
    echo "windows binary sha256: $(sha256sum "$STAGE_WIN/bin/kikgen-mpc-remote.exe" | cut -d' ' -f1)"
    x86_64-w64-mingw32-objdump -p "$STAGE_WIN/bin/kikgen-mpc-remote.exe" \
      | grep 'DLL Name' | sort -u | sed 's/^/  dep: /'
  fi
} > "$STAGE_LINUX/BUILD-INFO.txt"
[ "$HAVE_MINGW" = 1 ] && cp "$STAGE_LINUX/BUILD-INFO.txt" "$STAGE_WIN/BUILD-INFO.txt"

# --------------------------------------------------------------- smoke test
say "smoke-testing the packaged Linux binary"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT
"$STAGE_LINUX/bin/kikgen-mpc-remote" --help >/dev/null
# The shipped GUI must render headlessly (same rasteriser, no window). Keep the
# settings and the log in $TMP so nothing of the test lands in the package.
MPC_SETTINGS_PATH="$TMP/ui.ini" "$STAGE_LINUX/bin/kikgen-mpc-remote" --ui-snapshot "$TMP/ui.png" > "$TMP/ui.log" 2>/dev/null
[ -s "$TMP/ui.png" ] || { echo "smoke test: UI screenshot failed" >&2; cat "$TMP/ui.log"; exit 1; }
if command -v ffprobe >/dev/null 2>&1; then
  UI_SIZE="$(ffprobe -v error -show_entries stream=width,height -of csv=p=0 "$TMP/ui.png")"
  [ "$UI_SIZE" = "1180,760" ] || { echo "smoke test: unexpected UI size $UI_SIZE" >&2; exit 1; }
fi
# Protocol smoke test: the shipped binary in headless mode against the mock server.
"$STAGE_LINUX/extras/mock_server" --frames 60 --fps 30 > "$TMP/srv.log" 2>&1 &
SRV_PID=$!
for _ in $(seq 1 50); do
  PORT="$(sed -n 's/^port=//p' "$TMP/srv.log" | head -1)"
  [ -n "${PORT:-}" ] && break
  sleep 0.1
done
[ -n "${PORT:-}" ] || { echo "mock server did not start" >&2; exit 1; }
MPC_SETTINGS_PATH="$TMP/settings.ini" "$STAGE_LINUX/bin/kikgen-mpc-remote" --headless \
  --host 127.0.0.1 --port "$PORT" --password secret --frames 10 \
  --screenshot "$TMP/frame.png" --record "$TMP/clip.mov" --timeout 10000 > "$TMP/viewer.log"
kill "$SRV_PID" 2>/dev/null || true
wait "$SRV_PID" 2>/dev/null || true
grep -q '^connected=1' "$TMP/viewer.log" || { echo "smoke test: not connected" >&2; cat "$TMP/viewer.log"; exit 1; }
[ -s "$TMP/frame.png" ] && [ -s "$TMP/clip.mov" ]
if command -v ffprobe >/dev/null 2>&1; then
  ffprobe -v error -select_streams v:0 -show_entries stream=codec_name -of csv=p=0 "$TMP/clip.mov" \
    | grep -q mjpeg || { echo "smoke test: bad recording" >&2; exit 1; }
fi
echo "smoke test OK ($(sed -n 's/^frames=//p' "$TMP/viewer.log" | head -1) frames)"

# ------------------------------------------------------- file permissions
# The workspace may be built with a restrictive umask; make the packages
# world-readable and keep the executables runnable.
find "$DIST" -type d -exec chmod 755 {} +
find "$DIST" -type f -exec chmod 644 {} +
chmod 755 "$STAGE_LINUX/bin/kikgen-mpc-remote" "$STAGE_LINUX/extras/mock_server"
[ "$HAVE_MINGW" = 1 ] && chmod 755 "$STAGE_WIN/bin/kikgen-mpc-remote.exe"

# ------------------------------------------------------------------- macOS
if [ "$(uname -s)" = "Darwin" ] && command -v cmake >/dev/null 2>&1; then
  say "building macOS application"
  MAC_BUILD="$ROOT/build-dist-macos"
  cmake -S "$ROOT" -B "$MAC_BUILD" -DCMAKE_BUILD_TYPE=Release -DMPC_BUILD_TESTS=OFF >/dev/null
  cmake --build "$MAC_BUILD" -j"$(sysctl -n hw.ncpu)" >/dev/null
  STAGE_MAC="$DIST/kikgen-mpc-remote-$VERSION-macos"
  mkdir -p "$STAGE_MAC"
  cp -R "$MAC_BUILD/src/app/kikgen-mpc-remote.app" "$STAGE_MAC/"
  copy_docs "$STAGE_MAC"
  (cd "$DIST" && zip -qry "kikgen-mpc-remote-$VERSION-macos.zip" "kikgen-mpc-remote-$VERSION-macos")
fi

# ------------------------------------------------------------- archives
# The smoke tests must not leave settings or logs next to the shipped binary.
rm -f "$STAGE_LINUX/bin/audio.log" "$STAGE_LINUX/bin/crash.log" "$STAGE_LINUX/bin/RemoteScreenViewer.settings"
rm -f "$STAGE_WIN/bin/audio.log" "$STAGE_WIN/bin/crash.log" "$STAGE_WIN/bin/RemoteScreenViewer.settings"

say "creating archives"
(cd "$DIST" && tar -czf "kikgen-mpc-remote-$VERSION-$PLATFORM_LINUX.tar.gz" "kikgen-mpc-remote-$VERSION-$PLATFORM_LINUX")
if [ "$HAVE_MINGW" = 1 ]; then
  (cd "$DIST" && zip -qr "kikgen-mpc-remote-$VERSION-$PLATFORM_WIN.zip" "kikgen-mpc-remote-$VERSION-$PLATFORM_WIN")
fi

cp "$ROOT/CHANGELOG.md" "$DIST/RELEASE-NOTES.md"
cat > "$DIST/README.md" <<EOF
# kikgen-mpc-remote $VERSION — distribution

| package | contents |
|---|---|
| \`kikgen-mpc-remote-$VERSION-$PLATFORM_LINUX.tar.gz\` | Linux x86_64 viewer + docs + mock server |
| \`kikgen-mpc-remote-$VERSION-$PLATFORM_WIN.zip\` | Windows x64 viewer + docs |

Both packages also exist unpacked in this directory. Verify the downloads with:

    sha256sum -c SHA256SUMS

See \`RELEASE-NOTES.md\` for features and known limitations, and each package's
\`README.md\` for usage.
EOF
(cd "$DIST" && sha256sum *.tar.gz *.zip > SHA256SUMS 2>/dev/null || true)
rm -f "$DIST/.ctest.log"

# The distribution build trees are reproducible; keep dist/ as the only
# distribution directory in the working tree.
rm -rf "$LINUX_BUILD" "$WIN_BUILD" "$ROOT/build-dist-macos"

say "done"
du -sh "$DIST"
find "$DIST" -maxdepth 2 -type f | sort | sed "s|$ROOT/||"
