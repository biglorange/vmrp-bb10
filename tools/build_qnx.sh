#!/bin/sh
# Build the VMRP libretro core for BB10/QNX using the native ARM backend
# from the CURRENT source checkout.
# VMRP_ENABLE_MIDI=1 (default) builds the MIDI core; 0 builds no-MIDI.
# Git branch/commit/tag/dirty state is recorded for audit only and never gates the build.
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
MRP_DIR=$(CDPATH= cd -- "$HERE/.." && pwd)
PROJECT_ROOT=$(CDPATH= cd -- "$MRP_DIR/../.." && pwd)
[ -f "$MRP_DIR/Makefile.qnx.native" ] || { echo "missing MRP source/Makefile.qnx.native at $MRP_DIR" >&2; exit 1; }
[ -d "$PROJECT_ROOT/modules/midi-synth/include" ] || { echo "missing modules/midi-synth" >&2; exit 1; }
. "$PROJECT_ROOT/tools/build/env/qnx.sh"
command -v make >/dev/null 2>&1 || { echo "make not found" >&2; exit 1; }
command -v qcc >/dev/null 2>&1 || { echo "qcc not found in QNX environment" >&2; exit 1; }
MIDI=${VMRP_ENABLE_MIDI:-1}
if [ "$MIDI" = "1" ]; then
    TAG=midi; OUT_NAME=vmrp_libretro_qnx.so
else
    TAG=nomidi; OUT_NAME=vmrp_libretro_qnx-nomidi.so
fi
TS=$(date +%Y%m%d-%H%M%S)-$$
BUILD_DIR=${BUILD_DIR:-$PROJECT_ROOT/out/tmp/mrp-$TAG-$TS}
JOBS=${JOBS:-$(nproc 2>/dev/null || echo 4)}
mkdir -p "$BUILD_DIR" "$PROJECT_ROOT/out/cores"
make -C "$MRP_DIR" -f Makefile.qnx.native \
    CC=qcc BUILD_DIR="$BUILD_DIR" \
    VMRP_ENABLE_MIDI="$MIDI" \
    MIDI_DIR="$PROJECT_ROOT/modules/midi-synth" \
    -j"$JOBS"
[ -s "$BUILD_DIR/vmrp_libretro_qnx.so" ] || { echo "build produced no core library in $BUILD_DIR" >&2; exit 1; }
OUT_SO="$PROJECT_ROOT/out/cores/$OUT_NAME"
cp -f "$BUILD_DIR/vmrp_libretro_qnx.so" "$OUT_SO"
if [ -f "$PROJECT_ROOT/tools/build/source-state.py" ] && command -v python3 >/dev/null 2>&1; then
    python3 "$PROJECT_ROOT/tools/build/source-state.py" repo \
        --name mrp --path "$MRP_DIR" --rel-path projects/mrp --pretty \
        > "$OUT_SO.build-info.json" || true
fi
echo "bb10_version: ${BB10_VERSION:-unknown}"
echo "output: $OUT_SO (MIDI=$MIDI)"
