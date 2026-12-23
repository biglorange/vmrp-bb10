#!/bin/sh
# Build the SquirrelJME NanoCoat Java core for BB10/QNX and add it to the
# combined RetroArch BAR alongside the VMRP core.
set -eu

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
MRP_DIR=$(CDPATH= cd -- "$SCRIPT_DIR/.." && pwd)
BB10_DIR=$(CDPATH= cd -- "$MRP_DIR/.." && pwd)
NANO_DIR="$BB10_DIR/bb10-nanocoat"

"$NANO_DIR/scripts/build-core.sh"

mkdir -p "$MRP_DIR/dist/java/runtime"
cp -f "$NANO_DIR/dist/squirreljme_libretro_qnx.so" "$MRP_DIR/dist/java/"
cp -f "$NANO_DIR/dist/squirreljme_libretro.info" "$MRP_DIR/dist/java/"
cp -f "$NANO_DIR/dist/squirreljme-0.3.1-fast.jar" "$MRP_DIR/dist/java/runtime/"

ORIGINAL_BAR=${ORIGINAL_BAR:-/home/orange/data_new_whonnock/98_download/04_BBOS/RetroArch-Cascades-1_0_2_10.bar}
if [ -f "$ORIGINAL_BAR" ]; then
	python3 "$MRP_DIR/tools/repack_bar.py" \
		"$ORIGINAL_BAR" \
		"$MRP_DIR/dist" \
		"$MRP_DIR/dist/RetroArch-Cascades-1_0_2_10-mrp-java-unsigned.bar"
fi

echo "java core: $MRP_DIR/dist/java/squirreljme_libretro_qnx.so"
echo "class lib: $MRP_DIR/dist/java/runtime/squirreljme-0.3.1-fast.jar"
