# MRP MIDI audio (VMRP libretro core)

Status: integrated and enabled by default on 2026-12-05.

## Why

`星辰变` (and most packaged MRP titles) use Standard MIDI files for music.
The libretro frontend previously implemented only WAV/PCM:

```c
case VMRP_AUDIO_MIDI:
    return MR_FAILED;
```

The `.m` files that looked like a custom audio format are actually tile maps:
a 6-byte header (width, height, 16, 16) followed by width*height tile records
(3 bytes/tile for `神雕侠侣`; variable records for `星辰变`).  `星辰变` has only
two audio resources, `bg.mid` and `bg1.mid`, both standard SMF format 1.

## Implementation

- `midi-synth/` is a standalone C module (no libretro/VMRP dependency):
  - SMF format 0/1 parser, running status, multi-track merge
  - note on/off, program change, tempo, CC7 volume, CC10 pan
  - sine/square/triangle oscillators with ADSR
  - loop, stop, natural end, unload
- `vmrp-miyooflip/frontends/libretro/libretro.c`:
  - `VMRP_AUDIO_MIDI` loads and starts the module
  - the player is created lazily on the first MIDI request
  - WAV/PCM paths are unchanged
  - STOP is strict per type: MIDI, WAV/PCM, and unsupported types are isolated
  - WAV/PCM is rendered first, MIDI into a separate 735-frame buffer, then the
    two are summed and clamped
  - `retro_unload_game()` unloads the song; `retro_deinit()` destroys the player

## Build switches

```sh
# default: MIDI enabled
tools/build_qnx.sh

# MIDI disabled at compile time (module not linked)
VMRP_ENABLE_MIDI=0 make -C vmrp-miyooflip -f Makefile.qnx.native ...

# PLAY/STOP/START trace to data/vmrp/vmrp_audio.log
VMRP_AUDIO_DEBUG=1 make -C vmrp-miyooflip -f Makefile.qnx.native ...
```

`Makefile.qnx`, `Makefile.qnx.native` and `Makefile.libretro` all support the
same switches.

## Device validation (Q10)

| item | result |
| --- | --- |
| QNX native build | pass, no new warnings |
| `星辰变` startup BGM | pass |
| scene transition | progress bar is silent by game request; next map BGM starts |
| long stay / loop | pass |
| `wavtest_love` (WAV) | pass |
| `wavtest_mixed2` (Street Fighter 4) | in-game MIDI BGM pass; main menu has no BGM by game design, only WAV option sounds |
| simultaneous MIDI + WAV | module state tests pass; a device scene with both audible at once was not captured |
| frame rate / input | no observed regression |
| exit / re-enter | no MIDI-specific crash |

Final test core: `1582799980` (300232 bytes).
Previous daily core kept for rollback: `263365293`.

## Known issues (not MIDI regressions)

- The scene-transition progress bar is intentionally silent: the game issues
  `mr_playSound(MIDI, ...)` and then `mr_stopSound(MIDI)` seconds later.  The
  map track is a separate, later `PLAY` that is not stopped until the next
  transition.
- `Double Dragon 4` (`wavtest_mixed1`) does not call `mr_playSound(MIDI)` in
  the tested battle scene; only WAV effects appear in the trace.  The pre-MIDI
  core `263365293` is also silent at the same battle screen, so this is not a
  regression from MIDI support.  The BGM heard in some other version likely
  came from a different emulator/build or a different audio path (`mr_media`
  is not implemented here).
- `Street Fighter 4` (`wavtest_mixed2`) has no BGM on the main menu by game
  design; its BGM starts in-game.  The menu WAV option sounds therefore do not
  prove simultaneous MIDI + WAV output.
- Exiting an MRP game returns exit code 0 with no core dump; RetroArch ends the
  process rather than returning to the menu.  This predates the MIDI work.

## Host validation

The module also ships a host renderer and tests:

```sh
cd midi-synth
make
python3 tests/regress.py
./state_test /path/to/bg.mid /path/to/bg1.mid
```

See `midi-synth/README.md` for the host results and sanitizer runs.
