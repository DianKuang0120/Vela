#!/usr/bin/env bash
# Build the Vela shim for the OnePlus Ace 5 (giulia / SM8650).
set -euo pipefail
ROOT="$(cd "$(dirname "$0")" && pwd)"
BUILD="${BUILD_DIR:-$ROOT/build}"

cmake -S "$ROOT" -B "$BUILD" -G Ninja \
    -DCMAKE_BUILD_TYPE=MinSizeRel \
    -DVELA_LINK_ADDRESS=0x40200000 \
    -DVELA_RUNTIME_SLOT_SIZE=0x400000 \
    -DVELA_KEYS=ON

ninja -C "$BUILD"
echo "shim: $BUILD/vela.bin"
