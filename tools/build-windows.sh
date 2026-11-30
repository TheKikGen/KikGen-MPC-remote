#!/usr/bin/env bash
# Windows cross build with MinGW-w64: build/windows-mingw/src/app/kikgen-mpc-remote.exe
# The tests are POSIX only, so they are not built here.
# usage: tools/build-windows.sh [Debug|Release]
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_TYPE="${1:-Release}"
BUILD="$ROOT/build/windows-mingw"

if ! command -v x86_64-w64-mingw32-g++ >/dev/null 2>&1; then
  echo "x86_64-w64-mingw32-g++ not found (install mingw-w64)" >&2
  exit 1
fi

cmake -S "$ROOT" -B "$BUILD" \
  -DCMAKE_TOOLCHAIN_FILE="$ROOT/toolchain-mingw64.cmake" \
  -DCMAKE_BUILD_TYPE="$BUILD_TYPE" \
  -DMPC_BUILD_TESTS=OFF \
  -DCMAKE_EXE_LINKER_FLAGS="-static -static-libgcc -static-libstdc++"
cmake --build "$BUILD" -j"$(nproc)"
echo "binary: $BUILD/src/app/kikgen-mpc-remote.exe"
