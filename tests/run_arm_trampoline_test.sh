#!/bin/sh
# Build and run the ARM assembly-level regression test for
# vmrp_native_arm_call() on the host through qemu-arm-static.
#
# Usage: tests/run_arm_trampoline_test.sh [build-dir] [backend_native_arm.S]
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
    BUILD=$(mktemp -d "${TMPDIR:-/tmp}/mrp-arm-trampoline-test.XXXXXX")
fi
ASM=${2:-$REPO/backend_native_arm.S}

if ! command -v qcc >/dev/null 2>&1; then
    for env in \
        "$REPO/../../01_BB10/bb10-nanocoat/toolchain/bb10-env.sh" \
        "$REPO/../bb10-nanocoat/toolchain/bb10-env.sh" \
        "$REPO/../../bb10-nanocoat/toolchain/bb10-env.sh"
    do
        if [ -f "$env" ]; then
            # shellcheck disable=SC1090
            . "$env"
            break
        fi
    done
fi

command -v qcc >/dev/null 2>&1 || { echo "qcc not found" >&2; exit 2; }
command -v ld.lld >/dev/null 2>&1 || { echo "ld.lld not found" >&2; exit 2; }
command -v qemu-arm-static >/dev/null 2>&1 || { echo "qemu-arm-static not found" >&2; exit 2; }
[ -f "$ASM" ] || { echo "assembly source not found: $ASM" >&2; exit 2; }

echo "== build ARM native trampoline test =="
echo "asm=$ASM"
echo "build=$BUILD"
echo "qcc=$(command -v qcc)"
echo "ld.lld=$(command -v ld.lld)"
echo "qemu-arm-static=$(command -v qemu-arm-static)"
echo "qemu_version=$(qemu-arm-static --version 2>&1 | sed -n '1p')"
echo "host=$(uname -a)"

qcc -Vgcc_ntoarmv7le -marm -ffreestanding -fno-builtin -fno-stack-protector \
    -nostdlib -O1 -c "$HERE/arm_native_trampoline_test.c" -o "$BUILD/test.o"
qcc -Vgcc_ntoarmv7le -c "$HERE/arm_native_trampoline_test.S" -o "$BUILD/test_asm.o"
qcc -Vgcc_ntoarmv7le -c "$ASM" -o "$BUILD/backend_native_arm.o"
ld.lld -m armelf_linux_eabi -static -e _start -o "$BUILD/arm_native_trampoline_test" \
    "$BUILD/test.o" "$BUILD/test_asm.o" "$BUILD/backend_native_arm.o"
file "$BUILD/arm_native_trampoline_test"

echo "== run under qemu-arm-static =="
ulimit -c 0 2>/dev/null || true
cd "$BUILD"
if qemu-arm-static "$BUILD/arm_native_trampoline_test"; then
    echo "ARM_NATIVE_TRAMPOLINE_TEST_PASS"
    exit 0
else
    rc=$?
    echo "ARM_NATIVE_TRAMPOLINE_TEST_FAIL rc=$rc"
    exit "$rc"
fi
