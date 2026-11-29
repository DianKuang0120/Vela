#!/usr/bin/env bash
# Pack an ABL-loadable boot image: Android BaseImage + Vela shim + Manifest
# + optional Mu-Silicium UEFI FD.  Outputs go to <repo>/build by default.
#
# usage: ./pack.sh <stock-kernel-Image> <SILICIUM_UEFI.fd> [default-entry] \
#                  [rtc-offset-ms] [clock-utc-offset-seconds] [battery-mv-offset]
set -euo pipefail
ROOT="$(cd "$(dirname "$0")" && pwd)"
BASE="${1:-}"
FD="${2:-}"
DEFAULT="${3:-0}"
RTC_OFFSET_MS="${4:-0}"
CLOCK_UTC_OFFSET="${5:-28800}"
BATTERY_MV_OFFSET="${6:-0}"
OUT="${OUT:-$ROOT/build}"
if [[ -z "$BASE" || -z "$FD" ]]; then
    echo "usage: $0 <stock-kernel-Image> <SILICIUM_UEFI.fd> [default-entry] [rtc-offset-ms] [clock-utc-offset-seconds] [battery-mv-offset]" >&2
    exit 2
fi
SHIM="${SHIM:-$ROOT/build/vela.bin}"
if [[ ! -f "$SHIM" ]]; then
    echo "missing shim $SHIM; run ./build.sh first" >&2
    exit 2
fi
mkdir -p "$OUT"
exec python3 "$ROOT/tools/build_image.py" \
    --base-image "$BASE" \
    --shim "$SHIM" \
    --uefi-fd "$FD" \
    --out "$OUT" \
    --default-entry "$DEFAULT" \
    --timeout-ms 3000 \
    --rtc-offset-ms "$RTC_OFFSET_MS" \
    --clock-utc-offset-seconds "$CLOCK_UTC_OFFSET" \
    --battery-mv-offset "$BATTERY_MV_OFFSET"
