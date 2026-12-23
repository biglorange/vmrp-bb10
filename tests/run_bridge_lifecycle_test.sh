#!/bin/sh
# Build and run the host-side bridge multi-cycle lifecycle regression test.
#
# Usage: tests/run_bridge_lifecycle_test.sh [build-dir]
set -eu

HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO=$(CDPATH= cd -- "$HERE/.." && pwd)

if [ "$#" -ge 1 ]; then
    BUILD=$1
    case "$BUILD" in
        ""|"/"|"."|".."|"$REPO"|"$HERE")
            echo "refusing unsafe build directory: $BUILD" >&2
            exit 2
            ;;
    esac
    if [ -L "$BUILD" ] || { [ -e "$BUILD" ] && [ ! -d "$BUILD" ]; }; then
        echo "refusing symlink or non-directory build path: $BUILD" >&2
        exit 2
    fi
    if [ -d "$BUILD" ] && [ -n "$(ls -A "$BUILD" 2>/dev/null)" ]; then
        echo "refusing non-empty build directory: $BUILD" >&2
        exit 2
    fi
    mkdir -p "$BUILD"
else
    BUILD=$(mktemp -d "${TMPDIR:-/tmp}/mrp-bridge-lifecycle-test.XXXXXX")
fi

CC=${CC:-cc}
EXTRA_CFLAGS=${EXTRA_CFLAGS:-}

echo "== build bridge lifecycle test =="
echo "build=$BUILD"
echo "cc=$CC"

# shellcheck disable=SC2086
$CC -std=gnu99 -O1 -g -fPIC -ffunction-sections -fdata-sections \
    -DVMRP_LIBRETRO -DNETWORK_SUPPORT -DVMRP \
    -I"$REPO/header" -I"$REPO/frontends/libretro" $EXTRA_CFLAGS \
    -Wl,--gc-sections \
    "$HERE/bridge_lifecycle_test.c" "$REPO/bridge.c" "$REPO/memory.c" \
    "$REPO/arm_runtime.c" "$REPO/guest_memory.c" \
    -o "$BUILD/bridge_lifecycle_test"

echo "== run bridge lifecycle test =="
cd "$BUILD"
if "$BUILD/bridge_lifecycle_test"; then
    echo "BRIDGE_LIFECYCLE_RUNNER_PASS"
    exit 0
else
    rc=$?
    echo "BRIDGE_LIFECYCLE_RUNNER_FAIL rc=$rc"
    exit "$rc"
fi
