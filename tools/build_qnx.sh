#!/bin/sh
# Build the VMRP libretro core for BB10/QNX using the native ARM backend.
# VMRP_ENABLE_MIDI=1 (default) builds the production MIDI core; 0 builds no-MIDI.
set -eu
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
MRP_DIR=$(CDPATH= cd -- "$HERE/.." && pwd)
PROJECT_ROOT=$(CDPATH= cd -- "$MRP_DIR/../.." && pwd)
VERIFIED_COMMIT=72124d92d3be2abb53f1d9ff253959f347c0da34
. "$PROJECT_ROOT/tools/build/env/qnx.sh"
if ! git -C "$MRP_DIR" merge-base --is-ancestor "$VERIFIED_COMMIT" HEAD; then
    echo "error: $MRP_DIR HEAD does not descend from M11 verified commit $VERIFIED_COMMIT" >&2; exit 1
fi
if [ -n "$(git -C "$MRP_DIR" diff --name-only "$VERIFIED_COMMIT" HEAD -- . ':(exclude)tools' ':(exclude)docs' ':(exclude)tests' ':(exclude)BB10-ADAPTATION.md' ':(exclude).gitignore')" ]; then
    echo "error: $MRP_DIR production sources differ from verified M11 commit" >&2; exit 1
fi
if [ -n "$(git -C "$MRP_DIR" status --porcelain)" ]; then
    echo "error: $MRP_DIR working tree is dirty" >&2; exit 1
fi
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
cp -f "$BUILD_DIR/vmrp_libretro_qnx.so" "$PROJECT_ROOT/out/cores/$OUT_NAME"
echo "output: $PROJECT_ROOT/out/cores/$OUT_NAME (MIDI=$MIDI)"
