#!/bin/sh
# Build nano_j2me for BB10/QNX ARMv7 and add it to the combined RetroArch BAR.
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
MRP_DIR=$(CDPATH= cd -- "$SCRIPT_DIR/.." && pwd)
BB10_DIR=$(CDPATH= cd -- "$MRP_DIR/.." && pwd)
SRC_DIR="$MRP_DIR/third_party/nano-j2me-src"
BUILD_DIR="${BUILD_DIR:-}"
JOBS=${JOBS:-$(nproc)}

# PROFILE_TIMING=1 builds the diagnostic core (per-stage wall times and VM
# counters in the log and in <save_dir>/nano_j2me_profile.log) in its own
# build directory so it never overwrites a normal build's cache.
if [ "${PROFILE_TIMING:-0}" = "1" ]; then
	PROFILE_CMAKE="-DNJ_LIBRETRO_PROFILE_TIMING=ON"
	[ -n "$BUILD_DIR" ] || BUILD_DIR="$MRP_DIR/build/qnx-nano-j2me-profile"
else
	PROFILE_CMAKE="-DNJ_LIBRETRO_PROFILE_TIMING=OFF"
	[ -n "$BUILD_DIR" ] || BUILD_DIR="$MRP_DIR/build/qnx-nano-j2me"
fi

# shellcheck disable=SC1091
. "$BB10_DIR/bb10-nanocoat/toolchain/bb10-env.sh"

if [ "${CLEAN:-0}" = "1" ]; then
	rm -rf "$BUILD_DIR"
fi

cmake -S "$SRC_DIR" -B "$BUILD_DIR" -G Ninja \
	-DCMAKE_TOOLCHAIN_FILE="$BB10_DIR/bb10-nanocoat/toolchain/bb10-qnx.cmake" \
	-DCMAKE_BUILD_TYPE=Release \
	-DNJ_BUILD_TESTS=OFF \
	-DNJ_BUILD_SDL2=OFF \
	-DNJ_BUILD_CLI=OFF \
	-DNJ_BUILD_LIBRETRO=ON \
	-DNJ_LIBRETRO_NO_SHUTDOWN=OFF \
	-DNJ_BUILD_POSIX_NETWORK=OFF \
	-DNJ_BUILD_WEB=OFF \
	-DNJ_BUILD_EMBEDDED_PORTS=OFF \
	${TEST_FPS:+-DNJ_LIBRETRO_TEST_FPS=$TEST_FPS} \
	${TEST_FASTLOAD:+-DNJ_LIBRETRO_TEST_FASTLOAD=$TEST_FASTLOAD} \
	$PROFILE_CMAKE

cmake --build "$BUILD_DIR" --target nano_j2me_libretro --parallel "$JOBS"

mkdir -p "$MRP_DIR/dist/nano-j2me"
cp -f "$BUILD_DIR/libretro/nano_j2me_libretro.so" \
	"$MRP_DIR/dist/nano-j2me/nano_j2me_libretro_qnx.so"
cp -f "$SRC_DIR/src/port/libretro/nano_j2me_libretro.info" \
	"$MRP_DIR/dist/nano-j2me/nano_j2me_libretro.info"

echo "core: $MRP_DIR/dist/nano-j2me/nano_j2me_libretro_qnx.so"

ORIGINAL_BAR=${ORIGINAL_BAR:-/home/orange/data_new_whonnock/98_download/04_BBOS/RetroArch-Cascades-1_0_2_10.bar}
if [ -f "$ORIGINAL_BAR" ]; then
	python3 "$MRP_DIR/tools/repack_bar.py" \
		"$ORIGINAL_BAR" \
		"$MRP_DIR/dist" \
		"$MRP_DIR/dist/RetroArch-Cascades-1_0_2_10-mrp-java-unsigned.bar"
fi
