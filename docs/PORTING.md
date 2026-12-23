# VMRP on BlackBerry 10 — port notes

## Status

| Milestone | Status |
|---|---|
| 1. VMRP on Arch Linux | Done (video/input; WAV/PCM audio tested with a generated tone) |
| 2. Linux libretro core | Done (loads `.mrp`, RGB565 video, pointer/keyboard input, timer, WAV/PCM audio) |
| 3. QNX ARMv7 core | Cross-built and ELF-checked; not yet run on a device |
| 4. Game compatibility | `gxcb_n.mrp` boots to its map scene; MIDI BGM and networking still open |

## Repositories

- `vmrp-miyooflip/` — main implementation, now contains `frontends/libretro/`.
- `vmrp/` — reference implementation and Linux SDL build (`Makefile.linux`).
- `third_party/unicorn-src/` — Unicorn 1.0.2 source, patched for QNX (see below).
- `vmrp-miyooflip/compat_qnx.c` — QNX `vasprintf` compatibility shim.

## Linux libretro build

```sh
cd vmrp-miyooflip
make -f Makefile.libretro -j"$(nproc)"
```

Output: `build/libretro-linux/vmrp_libretro.so`.

Minimal harness:

```sh
cd bb10-mrp
gcc -O2 -o tests/libretro_harness tests/libretro_harness.c \
    -I vmrp-miyooflip/frontends/libretro -ldl

./tests/libretro_harness \
    ./build/libretro-linux/vmrp_libretro.so \
    ./tests/runtime /tmp/vmrp-save \
    ./tests/runtime/gxcb_n.mrp 500 /tmp/frame.ppm
```

The harness accepts synthetic input:

```sh
# click at 100,160 on frames 200..205
VMRP_CLICKS="100,160,200,206" ./tests/libretro_harness ...
# press Return on frames 300..305
VMRP_KEYS="13,300,306" ./tests/libretro_harness ...
# play a generated WAV to verify the audio path
VMRP_TESTWAV=/tmp/test-tone.wav ./tests/libretro_harness ...
```

## QNX build

```sh
cd bb10-mrp
./tools/build_qnx.sh
```

This builds the **native ARM backend** (`Makefile.qnx.native`) and refreshes
`dist/vmrp_qnx/` and `dist/RetroArch-Cascades-1_0_2_10-vmrp-unsigned.bar`.

The Unicorn build is still available, but it is not the BB10 default:

```sh
VMRP_BACKEND=unicorn ./tools/build_qnx.sh
```

**Why native is the default:** on the Q10 the Unicorn build of this core
crashes when Play is pressed (SIGSEGV reported in the host process, faulting
inside `libQtScript`, with no useful guest state). The native ARM backend is
the one the MRP titles were validated on, including input and Play handling.
Do not ship the Unicorn QNX core to a device.

Manual native build:

```sh
. ../bb10-nanocoat/toolchain/bb10-env.sh
make -C vmrp-miyooflip -f Makefile.qnx.native \
    BUILD_DIR="$PWD/build/qnx-core-native" -j"$(nproc)"
```

Output: `build/qnx-core-native/vmrp_libretro_qnx.so` (no separate Unicorn or
SDL library is needed).

The optional Unicorn build links Unicorn 1.0.2 statically:

```sh
make -C vmrp-miyooflip -f Makefile.qnx -j"$(nproc)"
```
Output: `build/qnx-core/vmrp_libretro_qnx.so`.

## Unicorn QNX patches

`third_party/unicorn-src` is Unicorn 1.0.2 with three local changes:

1. `CMakeLists.txt`: allow `UNICORN_TARGET_ARCH` to be supplied for cross
   builds instead of probing the host compiler with `-dM`.
2. `CMakeLists.txt` / `qemu/configure`: honor `QEMU_TARGETOS` and recognise
   `QNX`, so the build does not inherit `CONFIG_LINUX`.
3. `qemu/util/oslib-posix.c`: include `<signal.h>` on QNX instead of the
   non-existent `<sys/signal.h>`.

The QEMU configure call also receives `--cpu=arm`, the QNX compiler, and an
x86 host compiler.

Additional QNX source fixes in `vmrp-miyooflip`:

- `header/rbtree.h`: `RB_ROOT` is a plain `{ NULL, }` initializer.  QNX GCC
  4.6.3 rejects file-scope compound literals under `-std=gnu99`.
- `compat_qnx.c`: provides `vasprintf`, which the BB10 libc does not export.
- `bridge.c`: audio calls go through `vmrp_audio_play`/`vmrp_audio_stop` when
  `VMRP_LIBRETRO` is defined, so the core does not depend on SDL2_mixer.
- `frontends/libretro/libretro.c`: chooses a writable runtime directory and
  installs the game as `mythroad/<name>.mrp`, which some MRP applications need.

## ELF checks

```sh
export PATH="$QNX_HOST/usr/bin:$PATH"
ntoarm-readelf -d build/qnx-core/vmrp_libretro_qnx.so
ntoarm-nm -D -u build/qnx-core/vmrp_libretro_qnx.so
```

Expected dependencies: `libsocket.so.3`, `libm.so.2`, `libc.so.3`.
Unicorn is linked statically into the core; there is no `libunicorn.so.1`
dependency.

## Runtime layout

RetroArch's configured system directory is:

```
/accounts/1000/removable/sdcard/ROMS/system
```

Copy `dist/vmrp_qnx/runtime/*` there. The core copies the runtime into
`system/vmrp/` (or the save directory when writable) and installs the game as
`mythroad/<name>.mrp`, which some Mythroad applications require.

## SMS

`mr_sendSms()` is implemented as a local stub in `bridge.c`.  It never calls
the BB10 SMS/telephony APIs and always returns `MR_SUCCESS`.  When the caller
sets `MR_SMS_RESULT_FLAG`, a queued `MR_SMS_RESULT` success event is delivered
on the next frontend poll (`pollVmrpEvent()` in `retro_run()`).

## BB10 frontend compatibility

Old BB10 RetroArch 1.0.2 calls `retro_load_game_special` during
`init_libretro_sym()` even for single-content cores.  The VMRP core now
exports a stub returning `false`; without it the frontend logs
`Failed to load symbol: "retro_load_game_special"` and crashes in
`main_entry_iterate()`.

The BAR also appends sharp, aspect-correct scaling keys to
`native/retroarch.cfg`:

```ini
video_smooth = false
video_aspect_ratio_auto = true
video_scale_integer = false
video_crop_overscan = false
video_shader_enable = false
```

## Known risks

- The native QNX core runs on the Q10; the Unicorn QNX build crashes on
  Play (see the build section). On a new device, check `mmap` permissions
  and that the packaged QNX libc version matches.
- MIDI BGM is not synthesized yet; WAV and 8 kHz PCM are implemented.
- Networking is linked but not tested against a live server.
- The repacked BAR is unsigned and marked development-mode; it must be
  sideloaded in developer mode or re-signed.

## Shared Q10 key layout (MRP + Java)

The two cores use the same physical-to-key table on the Q10:

| physical | libretro | MRP key | Java key |
| --- | --- | --- | --- |
| K | A | 5 | 5 |
| U | L2 | 1 | 1 |
| O | R | 3 | 3 |
| J | R2 | 7 | 7 |
| L | L | 9 | 9 |
| M | Y | * | * |
| $ | R3 | # | # |
| N | L3 | 0 | 0 |
| Y / Q | B / X | soft right / left | soft right / left |
| I | Select | POWER | 0 |
| RShift | Start | SEND | 5 |

The frontend binding is `input_player1_a=k`, `l2=u`, `r=o`, `r2=j`, `l=l`,
`y=m`, `r3=dollar`, `l3=n`.  `input_hold_fast_forward` is cleared; fast-forward
is the `Space` toggle so `L` can be a game key.

Validation on the Q10 (2026-12-05): 1, 3, 5, `*` and `#` were exercised in an
MRP title and in a Java title and behave correctly.  7 and 9 are mapped but no
tested title used them yet; re-check the layout when a game does.
