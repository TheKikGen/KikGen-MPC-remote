#!/usr/bin/env bash
# Linux build: release binary in build/linux/src/app/kikgen-mpc-remote.
# usage: tools/build-linux.sh [Debug|Release]
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_TYPE="${1:-Release}"
BUILD="$ROOT/build/linux"

cmake -S "$ROOT" -B "$BUILD" -DCMAKE_BUILD_TYPE="$BUILD_TYPE" -DMPC_BUILD_TESTS=ON
cmake --build "$BUILD" -j"$(nproc)"
ctest --test-dir "$BUILD" --output-on-failure
echo "binary: $BUILD/src/app/kikgen-mpc-remote"
