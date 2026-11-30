#!/usr/bin/env bash
# macOS build: build/macos/src/app/kikgen-mpc-remote.app
# usage: tools/build-macos.sh [Debug|Release]
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_TYPE="${1:-Release}"
BUILD="$ROOT/build/macos"

if [ "$(uname -s)" != "Darwin" ]; then
  echo "this script must run on macOS (Cocoa backend)" >&2
  exit 1
fi

cmake -S "$ROOT" -B "$BUILD" -DCMAKE_BUILD_TYPE="$BUILD_TYPE" -DMPC_BUILD_TESTS=ON
cmake --build "$BUILD" -j"$(sysctl -n hw.ncpu)"
ctest --test-dir "$BUILD" --output-on-failure
echo "application: $BUILD/src/app/kikgen-mpc-remote.app"
