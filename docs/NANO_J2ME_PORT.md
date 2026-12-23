# nano_j2me on BlackBerry 10 / QNX

`nano_j2me` is a portable C99 J2ME runtime with a libretro core.  Unlike
SquirrelJME's current NanoCoat snapshot and FreeJ2ME, it loads a normal MIDlet
JAR itself and needs no external JVM.

## Build

```sh
cd bb10-mrp
./tools/build_nano_j2me.sh
```

This configures and builds:

```text
third_party/nano-j2me-src
build/qnx-nano-j2me/libretro/nano_j2me_libretro.so
```

and copies the deliverable to:

```text
dist/nano-j2me/nano_j2me_libretro_qnx.so
dist/nano-j2me/nano_j2me_libretro.info
```

The combined BAR is refreshed as:

```text
dist/RetroArch-Cascades-1_0_2_10-mrp-java-unsigned.bar
```

## CMake configuration

```sh
. ../bb10-nanocoat/toolchain/bb10-env.sh
cmake -S third_party/nano-j2me-src -B build/qnx-nano-j2me -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=../bb10-nanocoat/toolchain/bb10-qnx.cmake \
  -DCMAKE_BUILD_TYPE=Release \
  -DNJ_BUILD_TESTS=OFF \
  -DNJ_BUILD_SDL2=OFF \
  -DNJ_BUILD_CLI=OFF \
  -DNJ_BUILD_LIBRETRO=ON \
  -DNJ_BUILD_POSIX_NETWORK=OFF \
  -DNJ_BUILD_WEB=OFF \
  -DNJ_BUILD_EMBEDDED_PORTS=OFF
cmake --build build/qnx-nano-j2me --target nano_j2me_libretro \
  --parallel "$(nproc)"
```

## QNX changes

Only the libretro target needs an explicit socket library:

```cmake
if(CMAKE_SYSTEM_NAME STREQUAL "QNX")
  target_link_libraries(nano_j2me_libretro PRIVATE socket)
endif()
```

No runtime source changes were needed.  The libretro port already uses POSIX
threads, `clock_gettime`, `dirent`, `mmap` and the C library, all of which QNX
provides.  The core uses the POSIX headless port for file access.

## ELF checks

```sh
export PATH="$QNX_HOST/usr/bin:$PATH"
ntoarm-readelf -d dist/nano-j2me/nano_j2me_libretro_qnx.so
ntoarm-nm -D -u dist/nano-j2me/nano_j2me_libretro_qnx.so
```

Expected `NEEDED` entries:

```text
libsocket.so.3
libm.so.2
libc.so.3
```

Only weak unwind symbols (`__register_frame_info` etc.) remain unresolved.

## Runtime verification

Native Linux build of the same source and the same libretro ABI:

```sh
cmake -S third_party/nano-j2me-src -B build/linux-nano-j2me -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DNJ_BUILD_TESTS=OFF -DNJ_BUILD_SDL2=OFF -DNJ_BUILD_LIBRETRO=ON
cmake --build build/linux-nano-j2me --target nano_j2me_libretro -j"$(nproc)"
```

The harness loads the core and runs a JAR:

```sh
tests/libretro_harness \
  build/linux-nano-j2me/libretro/nano_j2me_libretro.so \
  /tmp/nj-save /tmp/nj-save \
  "/path/to/game.jar" 900 /tmp/nj.ppm
```

Observed with the real game JAR:

```sh
nano_j2me_deterministic=enabled nano_j2me_device=nokia6230 \
VMRP_PAD="8,200,206;4,230,236;8,300,306" \
tests/libretro_harness build/linux-nano-j2me/libretro/nano_j2me_libretro.so \
  /tmp/nj-save /tmp/nj-save \
  "/home/orange/data_new_whonnock/98_download/04_BBOS/星辰变之四九天劫.jar" \
  1800 /tmp/nj-lr-det.ppm
```

- nano_j2me 0.5.65, 1800 frames, 202 frame-hash changes
- 374 distinct colours, 73,580 non-black pixels in the final frame
- audio peak 11,422 (non-zero)
- device profile `nokia6230`

At 900 frames the same run reaches the game's SMS purchase prompt; the
repeated A/B/X/Start input in the 1800-frame run advances past it.  The core's
SMS path reports the purchase prompt as handled; no real SMS is sent.

`nano_j2me_deterministic=enabled` fixes the virtual clock to one 60 Hz step per
frame.  A test harness that calls `retro_run()` as fast as possible otherwise
runs too little virtual time for the game's splash timer; real RetroArch at
60 fps does not need this option.  `nano_j2me_device=nokia6230` selects the
handset identity the title expects.

The earlier SquirrelJME core cannot get this far because of its upstream
standalone-JAR TODO.

The QNX binary has not yet been executed on a physical BB10 device.

## Install

The BAR already contains:

```text
app/native/lib/nano_j2me_libretro_qnx.so
app/native/info/nano_j2me_libretro.info
```

Put games on the SD card:

```text
/accounts/1000/removable/sdcard/ROMS/<game>.jar
```

Choose **Mobile - J2ME (nano_j2me)** and load the JAR.  No class-library JAR,
JVM or BIOS is needed.

Saves go under:

```text
<RetroArch save directory>/nano_j2me/<normalized JAR stem>/
```

## BB10 exit behaviour

The QNX build enables `NJ_LIBRETRO_NO_SHUTDOWN`.  Old BB10 RetroArch can
unload the core from inside `retro_run()` when a core sends
`RETRO_ENVIRONMENT_SHUTDOWN`, which re-enters the libretro callbacks.  With the
option enabled, a MIDlet that calls `notifyDestroyed()` leaves RetroArch
running; close the content from the menu instead of letting the game terminate
the frontend.

If RetroArch still crashes on manual "Close Content", capture the new
`logs/log` and core dump.

## Audio notes

A captured run of `星辰变之四九天劫.jar` (1800 frames, deterministic clock)
produced 30 s of stereo PCM:

```text
peak        11324 / 32767
RMS         1971
clipped     0
max delta   6438
```

No clipping or sample discontinuities were found, so the remaining "noise" is
most likely the game's own MIDI/BGM rendered by the built-in synthesizer, not
the Q10 speaker or the core mixer.  Compare with another JAR and with
headphones before changing the mix.

## Q10 scaling

The QNX build defaults `nano_j2me_letterbox=enabled`.  A 240x320 MIDlet canvas
is copied 1:1 into a centered 320x320 square output; the Q10 frontend scales
that square to the 720x720 panel.  The game area becomes 540x720 with black
side bars, so the frontend cannot stretch the 3:4 picture to 1:1.  The core
also announces the 320x320 geometry with `SET_SYSTEM_AV_INFO` on the first
`retro_run()`.

The BAR config still sets `video_smooth=false` and
`video_aspect_ratio_auto=true` as a second line of defence.


The stock RetroArch config uses bilinear filtering and can stretch a 240x320
J2ME canvas to the 720x720 Q10 panel.  The BAR appends:

```ini
video_smooth = false
video_aspect_ratio_auto = true
video_scale_integer = false
video_crop_overscan = false
video_shader_enable = false
```

That keeps the 3:4 aspect ratio and nearest-neighbour sampling.  On an
existing install RetroArch may read `data/retroarch.cfg` instead of the
package's `native/retroarch.cfg`; apply the same keys there or reset the
config.

## Difference from the SquirrelJME core

The combined BAR also keeps the earlier SquirrelJME NanoCoat core for
comparison.  That core still stops at the upstream standalone-JAR TODO; use
`nano_j2me` for actual J2ME games.

## Known device issues

- **Q10 Wi-Fi can stop associating** (2026-12-04): the radio still scans
  networks but saved profiles no longer connect, which also drops the
  Tailscale/SSH link used to push cores.  Reboot the phone to restore it.
  Treat this as an open issue; until it is understood, keep a USB cable and
  an offline copy of the current core on the host.
- **USB is not a fallback on this host yet**: the Q10 enumerates as
  `0fca:8017` with CDC/MDLM interfaces, but the running Arch kernel
  (`7.3.6-arch1-1`) has no `cdc_ether`/`rndis_host` modules installed (only
  `7.3.6-arch1-2` is present), so no `usb0` appears.  Either reboot the host
  into the installed kernel or install the matching module tree before
  relying on USB networking.

## Q10 pacing and interpreter measurements (2026-12-05)

A Q10 (dual-core Krait, 1.5 GHz) running Assassin's Creed exposed three pacing
defects in the libretro port that do not show up on a desktop, where the VM is
never the slow side of a frame.  Measured with `bench.jar` (fixed bytecode
loop) and the profiling core (`PROFILE_TIMING=1`):

- **The interpreter itself runs at ~9 M bytecodes/s on the Q10** (98% of one
  core, no sleeps), against ~120 M/s for the desktop CLI on the same fixture.
  That is the hardware ceiling this core has to live with; the JIT does not
  cover ARMv7, so a title whose frame costs 1.5 M bytecodes cannot exceed
  roughly 6 fps here.
- **Short sleeps were rounded up to a whole frontend frame.**  The virtual
  clock advances once per `retro_run()`, so `Thread.sleep(5)` waited for the
  next 60 Hz tick: 5 ms requested, 13.8 ms observed.  J2ME titles poll with
  `sleep(1..16)` constantly, so their loops ran ~3x slow while the CPU sat
  idle.  `nano_j2me_sleep=realtime` (now the default) serves sub-frame sleeps
  in wall time and leaves long sleeps on the clock.
- **`port.idle` waited for a whole tick.**  `frame_pace()` calls `idle()` once
  per frame only to give the RTOS a chance to run, but the port parked the VM
  thread until the next `retro_run()`, wasting ~40% of the CPU on a device
  whose frontend is just waiting for vsync.  It now yields for 1 ms while the
  frontend is alive, and keeps the clock wait for pause/state requests.
- **The per-frame Java budget was a fixed 8 ms**, which is half of a 60 Hz
  frame but only a quarter of a 30 fps one; measured against the tick-based
  virtual clock it left a 30 fps title one 16.7 ms tick of work per 33 ms
  frame.  The budget now scales with `1000 / fps_cap` minus a 3 ms reserve.

Effect on the Q10, same fixture: 5.4 -> 8.7 M bytecodes/s at a 30 fps cap
(94% CPU), sleep wait 13.8 -> 6.1 ms, and AC's rendering windows now reach the
30 fps cap.  Loading stays around 75 s because roughly two thirds of it is the
title's own 5 ms loader polling, not interpreter time.

Remaining levers, in order of expected value: an automatic fast-forward while
the title is still loading (compress the loader's sleeps), 60 fps as the
default for time-based titles, and an ARMv7 JIT (months of work, see
`third_party/nano-j2me-src/docs/JIT.md`).

## Shared Q10 key layout (Java + MRP)

Java uses the same physical-to-key table as the MRP core; the authoritative
table is in `docs/PORTING.md` under "Shared Q10 key layout".  In short:
`K=5`, `U=1`, `O=3`, `J=7`, `L=9`, `M=*`, `$=#`, `N=0`, `Y/Q` soft right/left.
`L` was the hold-fast-forward key and now sends key 9; fast-forward is the
`Space` toggle.  7 and 9 are untested against a title so far.

## Q10 performance baseline and JIT decision (2026-12-05)

Measured on the Q10 with Assassin's Creed 2007 and the fixed `bench.jar`
(112,117,067 logical bytecodes, `BENCH sum=-136042548 s=5`).  Two profiling
rounds, not three independent repeats; treat the numbers as a working baseline,
not a formal benchmark report.

| build | wall | notes |
| --- | --- | --- |
| interpreter, fusion on | 12,504 ms | 62,513,694 dispatches |
| interpreter, `NJ_ENABLE_SUPERINSTR=0` | 11,957 ms | 112,117,067 dispatches |
| ARMv7 JIT (`CALL_EXITS=0`) | 14,520 ms | 112,117,067, 71% native, faults 0 |

The JIT is semantically consistent on this workload (same checksum, same
logical bytecode count, zero faults) but **16-21% slower** end to end: its
native bytecode rate is about 5.5 M/s, below the interpreter.  More opcode
coverage will not fix that; only a register-allocating/call-capable redesign
could change the performance case.

AC's active windows (13 windows across two rounds, medians):

```
paint total     822-892 ms/s
gfx_total        64-80 ms/s     (drawImage ~31, other ~10, rest <5)
present wait      ~1 ms/s
paint_insns      2.74 M/s       of ~2.8 M/s total interpreter dispatches
paint rate       3.46 M dispatch/s inside paint_active
GC / decode      0
```

So the time is Java execution inside `paint()` (the game runs its logic and
drawing there), not C rasterization, present, GC or decoding.  `paint_java` is
a residual (`paint - gfx`), not a direct measurement of pure Java time; the
`paint_insns` rate is the direct evidence.

Decision:

1. The interpreter stays the default engine.
2. The ARMv7 JIT stays experimental and off by default; do not expand opcode
   coverage further.
3. Do not prioritize Graphics API optimization.
4. Keep the port tuning (realtime short sleeps, 1 ms idle yield, frame-scaled
   scheduler budget, fastload, 60 fps default, shared key layout).
5. If work continues, study the interpreter dispatch path and AC's Java hot
   spots, not more baseline-JIT coverage.
