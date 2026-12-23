# ARMv7 / Q10 JIT implementation plan

This plan turns the findings in `REPORT.md` into stages that each end in a
testable artifact.  It assumes one engineer familiar with ARMv7 and the
nano_j2me JIT contract; one engineer-week is five working days.  Estimates are
for implementation plus unit tests, not for the later multi-title performance
campaign.

Target assumptions:

* Q10: ARMv7-A Krait, 1.5 GHz, VFPv3-D16, no NEON, QNX Neutrino.
* Toolchain: `qcc -Vgcc_ntoarmv7le` (GCC 4.6.3), default
  `-march=armv7-a -mfpu=vfpv3-d16 -mfloat-abi=softfp -mthumb`.
* The interpreter is the correctness oracle.  Every stage must keep the
  default build (`NJ_ENABLE_JIT=0`) byte-identical and zero-cost.
* Do not enable the JIT by default on BB10 until Stage 3 and Stage 5 pass.

---

## Stage summary

| Stage | Deliverable | Effort |
|---|---|---:|
| 0 | Baseline check: threaded-dispatch A/B on Q10 | 0.3 week |
| 1 | QNX executable memory + cache-flush prototype in the libretro port | 1 week |
| 2a | Minimal ARM-mode integer block backend (locals, constants, arithmetic, branches, loops) | 4 weeks |
| 2b | Fields, arrays, static fields, `idiv`/`irem` coverage | 3 weeks |
| 3 | Correctness harness and game corpus | 2.5 weeks |
| 4a | Performance tuning (cache, register use, block chaining, Thumb-2 option) | 3 weeks |
| 4b | Optional coverage extension: `long`, direct calls/returns | 5 weeks |
| 5 | Fallback, compatibility, build/runtime options, docs | 1.5 weeks |
| **MVP (0+1+2a+2b+basic 3)** | Working, tested block JIT on Q10 | **9-10 weeks** |
| **Production (0-4a+5)** | Tuned, default-off, corpus-validated JIT | **18-22 weeks** |
| **With 4b** | Higher-coverage JIT that can approach 2.5-3.5x on real titles | **23-27 weeks** |

Contingency: add 20% for on-device debugging, QNX/toolchain surprises and
performance regressions.  The "months of work" note in
`third_party/nano-j2me-src/docs/NANO_J2ME_PORT.md:270-273` is consistent with
the production estimate.

---

## Stage 0 - Baseline check (0.3 week)

**Goal:** establish the honest interpreter baseline before crediting the JIT.

The current BB10 CMake build sets `NJ_THREADED_DISPATCH=0` because it is a cross
build (`third_party/nano-j2me-src/CMakeLists.txt:184-188`;
`bb10-mrp/build/qnx-nano-j2me/CMakeCache.txt:510`).  The desktop default is 1.
Part of the Q10/desktop gap may be dispatch mode rather than CPU.

Tasks:

1. Build the same core with `-DNJ_THREADED_DISPATCH=1` (no source change).
2. Run `bench.jar` with the same heap/fps/stats arguments used for the
   existing 9 M/s measurement, 5 alternating runs, both with the default
   superinstructions and with `-DNJ_ENABLE_SUPERINSTR=0`.
3. Record min/median and confirm `BENCH sum=-136042548 s=5` is unchanged.
4. Note that installing the JIT bypasses interpreter fusions
   (`docs/JIT.md:262-267`), so the JIT-off baseline for later A/B must be the
   fastest interpreter configuration, not a deliberately weakened one.

Acceptance:

* A/B numbers recorded in `docs/NANO_J2ME_PORT.md` (or a new note).
* If threaded dispatch gives a large win, all later JIT measurements use the
  best interpreter as the baseline, not the current switch build.

Effort: 1-2 days.  This is optional for the JIT itself but prevents a
misleading speedup claim.

---

## Stage 1 - Executable memory and cache flush on QNX (1 week)

**Goal:** prove on the actual Q10 that an app-private mapping can be written,
committed, executed, rewritten and executed again, and measure the flush cost.

### Files

Add:

* `bb10-mrp/tests/qnx_code_mem_probe.c` - standalone QNX test program, not
  linked into the runtime.
* `bb10-mrp/tools/build_qnx_code_mem_probe.sh` - cross-compiles with
  `qcc -Vgcc_ntoarmv7le -O2`, optionally pushes/runs over SSH.

Modify:

* `third_party/nano-j2me-src/src/port/libretro/nj_port_libretro.c`
  * add `#include <sys/mman.h>`, `#include <unistd.h>`, `#include <errno.h>`;
  * add a small `lr_code_block` header (total length) and
    `lr_code_alloc`, `lr_code_commit`, `lr_code_free`;
  * set `s->port.code_alloc`, `s->port.code_commit`, `s->port.code_free` in
    `lr_port_init()` near the other callbacks (currently around
    `:3390-3407`; the port struct is zeroed at `:3363`).

The implementation should follow the reference POSIX port
(`third_party/nano-j2me-src/src/port/posix/nj_port_headless.c:315-417`), with
QNX-specific commit:

```c
p = mmap(NULL, total, PROT_READ | PROT_WRITE,
         MAP_PRIVATE | MAP_ANON, -1, 0);
/* write code */
msync(base, total, MS_SYNC | MS_INVALIDATE_ICACHE);
mprotect(base, total, PROT_READ | PROT_EXEC);
__builtin___clear_cache(code, code + n);
```

`MS_INVALIDATE_ICACHE` is defined in
`target_10_3_1_995/qnx6/usr/include/sys/mman.h:125`; `msync` is at `:203`.
`__builtin___clear_cache` lowers to `__clear_cache` ->
`msync(start, len, MS_INVALIDATE_ICACHE)` in this toolchain (verified by
compiling/disassembling during research).  There is no `cacheflush.h` in the
target headers.

### Probe cases

1. `movw r0, #0x1234; bx lr` -> call returns 0x1234.
2. `add r0, r0, r1; bx lr` -> call returns the sum of the two arguments
   (proves the AAPCS argument/return path from Thumb C into ARM code).
3. Rewrite the same page with a different constant, commit again, call again
   -> the new value is returned (proves the I-cache flush; without it the old
   instruction may still execute).
4. After `mprotect(RX)`, attempt a store from C; record whether it faults.  If
   it does not, the mapping is RWX and the port must log that.
5. Loop 1,000 commit+call cycles and report total/mean time.  This is the
   first data point for code-commit cost.
6. Print `errno` and return values for `mmap`, `mprotect`, `msync`; print
   `getpagesize()`.

### Acceptance

* On the Q10, cases 1-3 pass; the log shows the second call returns the new
  value.
* The probe runs from the same signed/loaded shared-library environment as the
  nano core, not only as a standalone root process.  If a standalone binary
  works but the core does not, Stage 1 is not complete: the core needs its own
  in-process probe or a runtime log line.
* `code_alloc` returns 4-byte-aligned memory; `code_free` munmaps exactly the
  same range; no leaks over 1,000 iterations (`showmem`/`pidin` or the
  probe's own counter).
* If RX fails and RWX works, document the fallback and keep it behind a config
  switch.  If both fail, stop: the JIT is not viable on this sandbox.

Effort: 1 week (3 days implementation, 2 days device iteration/logging).

---

## Stage 2a - Minimal ARM-mode integer block backend (4 weeks)

**Goal:** compile a straight-line integer window and a bounded loop, execute it
from the existing probe path, and match the interpreter exactly.

This is the first real backend.  Emit **ARM (A32)**, not Thumb-2, for v1.  Use
`nj_jit_arm64.c` for scan/label/exit/fault structure and `nj_jit_rv32.c` for
32-bit slot/field/array semantics.  Do not copy ARM64 instruction encodings.

### Files

Add:

* `third_party/nano-j2me-src/src/core/nj_jit_armv7.c` (~1,400-1,800 lines):
  * writer: `nj_u1 *buf`, used/capacity, `failed`, fixups;
  * little-endian `u32` emitter;
  * ARM encoders: data processing, `movw/movt`, `ldr/str` (imm/reg),
    `ldrb/ldrh/ldrsb/ldrsh`, `strb/strh`, `mul`, `cmp/tst`, `b/bcond`,
    `bx lr`, `push/pop`, `add/sub`, shifts, `sdiv/udiv` (guarded);
  * scan/decode copied in shape from `nj_jit_arm64.c:967-1113`, with opcode
    coverage from RV32;
  * `nj_armv7_analyze` / `nj_armv7_compile`;
  * prologue `push {r4-r8, lr}`, epilogue `pop {r4-r8, pc}`, shared exit/fault
    stubs;
  * slot addressing with `lsl #3` and `movw/movt` for large offsets.
* `third_party/nano-j2me-src/tests/test_jit_armv7.c` - port the structure of
  `tests/test_jit_arm64.c`; encode-only checks plus actual generated-code
  execution under `qemu-arm` or on device.
* `third_party/nano-j2me-src/tools/check_jit_armv7.sh` - pattern from
  `tools/check_jit_arm64.sh`; host encode tests, `qemu-arm` execution, QNX
  compile-only variant.

Modify:

* `third_party/nano-j2me-src/include/nj2me/nj_config.h`
  * add `NJ_JIT_HOST_ARM32` detection.  GCC 4.6 does not reliably define
    `__ARM_ARCH`, so use
    `defined(__arm__) && (defined(__ARM_ARCH_7A__) || \
     (defined(__ARM_ARCH) && __ARM_ARCH >= 7)) && little-endian`.
    The backend emits ARM regardless of the C compiler's Thumb mode, so do not
    gate on `__thumb__`;
  * add `NJ_JIT_ARM_IDIV` (default 1 for the Q10 target; 0 declines
    division), `NJ_JIT_ARM_THUMB` (default 0), `NJ_JIT_ARM_VFP` (default 0);
  * include `NJ_JIT_HOST_ARM32` in `NJ_JIT_HOST_SUPPORTED`
    (`nj_config.h:777-802`);
  * validate the new macros are 0/1, like the existing ones.
* `third_party/nano-j2me-src/src/core/nj_jit.c:108-121`
  * add `#elif NJ_JIT_HOST_ARM32` mapping to `nj_armv7_compile/analyze` and
    `NJ_JIT_ENGINE_NAME "armv7-baseline"`.
* `third_party/nano-j2me-src/src/core/nj_jit_internal.h` and
  `docs/JIT.md:199-204`
  * amend the block contract wording from "caller-saved registers, never
    changes the native stack" to "caller-saved registers, or callee-saved
    registers saved and restored; native `sp`/`lr` are unchanged on return".
    ARMv7 cannot do field/array addressing with only `r0-r3`/`r12`; the
    recommended design uses `push {r4-r8, lr}` / `pop {r4-r8, pc}` on every
    exit, including fault stubs.  This is a comment/contract clarification, not
    a change to `nj_jit.c`'s C entry path; review it with the existing
    contract tests.
* `third_party/nano-j2me-src/CMakeLists.txt:255-258`
  * add `src/core/nj_jit_armv7.c`.
* `third_party/nano-j2me-src/CMakeLists.txt:1073-1092`
  * add `test_jit_armv7`; register it only when the JIT is enabled, matching
    the other backend tests.
* `third_party/nano-j2me-src/tests/test_jit.c`
  * add `NJ_JIT_HOST_ARM32` to host-specific test branches where the existing
    tests distinguish ARM64/x86-64/RV32 (e.g. `:326`, `:391`, `:410`,
    `:1175`).
* BB10 build: `bb10-mrp/tools/build_nano_j2me.sh`
  * add an opt-in `JIT=1` that passes `-DNJ_ENABLE_JIT=1`; keep the default 0.

### Opcode scope for 2a

Implement the same core as the RV32/ARM64 backends:

* `nop`, `aconst_null`, `iconst_*`, `bipush`, `sipush`, `ldc/ldc_w` for
  numeric Integer/Float constants;
* `iload/istore/aload/astore` and the `_0.._3` forms; 16-bit local indices;
* `iadd/isub/imul/ineg`, `iand/ior/ixor`, `ishl/ishr/iushr`, `iinc`;
* `pop/pop2/dup/dup2/swap` and simple stack copies;
* `if<cond>`, `if_icmp<cond>`, `if_acmpeq/ne`, `ifnull/ifnonnull`, `goto`;
* forward internal labels, forward exits, one backward branch to the block
  entry with an empty operand stack (loop), budget check at the loop head;
* `ldc` for numeric constants only; object/String constants stay interpreted.

Do **not** implement in 2a: fields, arrays, static fields, division, `long`,
float/double arithmetic, calls, returns, allocation, monitors, switches,
exceptions.

### Acceptance

* `ctest -R 'test_jit|test_jit_armv7|test_engine|test_lifecycle'` passes with
  `NJ_ENABLE_JIT=1`.
* `test_jit_armv7` executes at least the same block shapes as
  `test_jit_arm64`: constants, locals, add/sub/mul, shifts, branches, loops,
  capacity limits, fault-at-entry, stack/local bounds.  Compare complete
  frame bytes against an independent C oracle.
* A C harness checks that every exit path restores `sp`, `r4-r11` and `lr`
  (save them before the call, compare after), including fault stubs and
  budgets 0/1/quantum.  This replaces the ARM64 test's "caller-saved/native SP"
  assertion with the balanced-save rule in §2a.
* On the Q10, a custom `JitProbe` fixture executes a compiled block:
  `executed_blocks > 0`, `faults == 0`, the program output is identical to the
  interpreter, and `vm->insns` is the same.
* `bench.jar` in `NJ_JIT_MODE_PROBE_ONLY` produces the same output and stats;
  execute mode must not corrupt `BENCH sum`.
* No writable statics: `bash tools/check_no_statics.sh` passes.

Effort: 4 weeks (2 weeks encoder/scan, 1 week integration/debug, 1 week tests).

---

## Stage 2b - Fields, arrays, static fields, division (3 weeks)

**Goal:** reach the RV32 coverage that matters for game loops: instance fields,
typed arrays, static fields, `arraylength`, `idiv`/`irem`.

### Files

* `third_party/nano-j2me-src/src/core/nj_jit_armv7.c`
  * port field/array logic from `nj_jit_rv32.c:850-935`;
  * use `RV_OBJ_DATA=4`, `RV_OBJ_LENGTH=8`, `RV_OBJ_KIND=16`,
    `RV_OBJ_AFLAGS=18` (`nj_jit_rv32.c:40-43`) or `offsetof(nj_object, ...)`;
  * field loads: `ldrsb/ldrb`, `ldrsh/ldrh`, `ldr`; reference fields 4 bytes;
  * arrays: null, kind, length, element-flag guards in interpreter order;
    `iaload/iastore` 4 bytes, `baload/bastore` 1, `caload/castore` 2,
    `saload/sastore` 2, `aaload` 4, `arraylength`;
  * static fields: `vm->statics + offset`, class-state guard when the owner is
    not `NJ_CLASS_READY` (port `nj_jit_rv32.c:882-906`);
  * `idiv/irem`: guard zero and `INT_MIN / -1`, then `sdiv`; if
    `NJ_JIT_ARM_IDIV=0`, end the block before the opcode.
* `third_party/nano-j2me-src/tests/test_jit_armv7.c`
  * add field/array/static/division cases, including sign extension, boolean
    vs byte arrays, `char` zero extension, reference arrays, wide padding.
* `third_party/nano-j2me-src/tests/test_jit_perf.c` / `tests/jitperf` - no
  changes expected; the existing 8 kernels become the acceptance corpus.

### Acceptance

* `jitperf.jar` all 8 kernels: interpreter vs execute checksums identical;
  `fallback_ratio < 0.05` for locals/constants/fields/arrays/branches;
  `code_alloc`/`code_free` paired; no faults.
* `test_jit_armv7` covers every typed field/array and the division edge cases.
* On the Q10, a field/array-heavy game scene stays stable for 10 minutes with
  JIT execute mode and no crash.
* Code size: one loop block for the mixed kernel stays under the existing
  `NJ_JIT_MAX_CODE_BYTES` (2048) and the cache does not thrash.

Effort: 3 weeks (2 weeks encoder, 1 week tests/device).

---

## Stage 3 - Correctness harness and corpus (2.5 weeks)

**Goal:** make byte-equivalence a repeatable process, not a one-off.

### Files

Add:

* `bb10-mrp/tools/run_q10_jit_ab.sh` - builds two cores (JIT off/on), pushes
  them to the Q10, runs the same JAR with a fixed input script and deterministic
  timing, pulls logs and frame dumps, and diffs them.
* `bb10-mrp/tests/jit_corpus/README.md` and input scripts - list of titles and
  exact navigation/timing; no game binaries in the repo.
* `third_party/nano-j2me-src/tests/jitprobe/JitProbe.java` (or extend
  `tools/make_bench_jar.sh`) - a minimal fixture with known integer blocks for
  the first end-to-end test.

Modify/extend:

* `third_party/nano-j2me-src/tools/check_jit_armv7.sh`
  * configurations: ARM mode, `NJ_JIT_ARM_IDIV=0/1`, `NJ_JIT_ARM_VFP=0`,
    stats on/off, cache entries 1/64/256, min block 1/4/8, max block 32/64;
  * encode-only on hosts without qemu-arm; `--require-execution` for CI.
* `third_party/nano-j2me-src/tests/test_jit_armv7.c`
  * complete-frame byte comparison for every accepted prefix;
  * fault tests at every stack depth; capacity rollback; local aliases;
  * guard pages (inaccessible page) for truncation behavior, as the ARM64 test
    does (`tests/test_jit_arm64.c:1388`, `:1753`).
* `third_party/nano-j2me-src/tests/test_engine.c` - no source change expected;
  run it with the ARMv7 backend and confirm the full-log/insns/native_calls/
  released-block equality.
* `third_party/nano-j2me-src/tests/test_lifecycle.c` - two-thread fairness
  under JIT; no change expected.

### Corpus

Use at least:

* `tests/fixtures/bench.jar` (call-heavy, the existing behavior oracle);
* `tests/fixtures/jitperf.jar` (8 kernels, native coverage);
* Assassin's Creed (the 1.5 M bytecode/frame target);
* Bounce Tales 2.0.3 and ACH1945 Lite (the existing JIT game controls,
  `docs/JIT_GAME_CACHE.md:47-55`);
* one 3D/Mascot title and one long-session RPG if available;
* `tests/fixtures/hardening_malformed.jar` (malformed input, must not crash).

For each title, record: JAR size/hash, fixed input script, frame count, final
frame CRC, full log, `vm->insns`, JIT stats (`compiled`, `executed_blocks`,
`bytecodes`, `faults`, `code_bytes`, `metadata_bytes`, `fallback_ratio`).

### Acceptance

* 30-minute runs on AC/Bounce/1945 with JIT execute mode: final frame CRC and
  program log identical to the interpreter run; zero JIT faults; code memory
  returns to 0 on teardown; no leak in `pidin`/`showmem`.
* `hardening_malformed.jar`: same exception/exit behavior with JIT on and off;
  no SIGSEGV/SIGILL.
* `test_engine` and `test_lifecycle` pass on the Q10 binary (or a qemu-arm
  proxy for the non-QNX parts).
* A written report of coverage (`native_bytecodes / total`) per title.

Effort: 2.5 weeks (1 week test expansion, 1 week device/corpus harness,
0.5 week documentation).

---

## Stage 4a - Performance tuning (3 weeks)

**Goal:** turn a correct backend into a useful one without changing semantics.

Candidates, in order of expected value:

1. **Block chaining / continuation.**  When a block exits at a hot compiled
   pc, re-enter the next block in the same C call instead of returning to the
   interpreter for a probe.  This keeps the block contract (`completed` and
   exits are still reported) but needs a bounded trampoline in `nj_jit.c` or a
   backend-level dispatcher.  Test quantum accounting exactly: one C return per
   `NJ_SCHED_QUANTUM`, no starvation.
2. **Register use / slot caching.**  ARM has more registers than RV32; cache
   one or two frame slots across adjacent bytecodes, with the same
   conservative write-through rules as `NJ_JIT_RV32_REG_CACHE`
   (`nj_jit_rv32.c:50-60`, `:110-240`).  Measure against the simple
   load/store-per-op version.
3. **Cache sizing.**  Try 128/256 entries, 4 ways, 16-32 KiB method arena,
   larger `NJ_JIT_MAX_BLOCK_INSNS` where the loop body needs it.  Watch
   `code_evictions`, `method_map_evictions`, `peak_code_bytes` and I-cache
   behavior.
4. **Thumb-2 emitter.**  Optional `NJ_JIT_ARM_THUMB=1`; target 20-30% code-size
   reduction.  Do not do this before ARM is correct; the IT/branch encoding is
   a new source of bugs.
5. **VFP float/double.**  Only if the corpus shows FP arithmetic in hot loops.
   Save/restore FPSCR and use `d0-d7`; otherwise leave FP interpreted.
6. **Field/array specialization.**  Avoid redundant null/kind/length guards
   within one block when the same array/base is provably unchanged; keep the
   fault order.  This is an optimization, not a coverage change.

### Acceptance

* `jitperf` steady-state: locals/constants/branches >=3x, fields/arrays >=2x
  vs the best interpreter (threaded or switch, whichever is faster).
* `bench.jar` end-to-end no worse than the best interpreter; if it is worse,
  fix coverage or leave the JIT off for that title.
* AC heavy frame: target >=10 fps (1.7x) with 2a/2b; >=12 fps (2x) after 4a.
* Startup: JIT-on load time within +5% of interpreter (the Q10 load is already
  ~75 s, mostly the title's own polling; do not add compilation stalls).
* No increase in `faults`, `fallback_ratio`, or code memory beyond the
  configured budget.

Effort: 3 weeks.  If block chaining touches `nj_jit.c`, add a Reviewer pass
(per the project cost policy) because it changes the shared contract.

---

## Stage 4b - Optional coverage extension (5 weeks)

This is what turns a 1.3-2x baseline into a possible 2.5-3.5x on real titles.
It is deliberately separate: it changes the JIT's scope and needs its own
correctness work.

1. **`long` arithmetic** (2 weeks).  Two-register 64-bit add/sub/neg, multiply
   low/high with `umull/smull`, shifts, compares.  Same slot rules as the
   interpreter.  `long` is common in game physics and score code and currently
   ends every block.
2. **Direct calls/returns** (3 weeks).  Add the `interp_invoke()` hook described
   in `docs/JIT.md:822-831`: after `nj_frame_push()` of a Java callee, ask the
   engine whether the callee has compiled code and enter it.  Define the
   compiled-frame return path exactly like `DO_RETURN`
   (`docs/JIT.md:596-604`), including the void-return case.  Native calls,
   monitors and allocation still end the block.  This is the highest-risk item:
   it touches frame ownership, GC roots and the interpreter/engine transfer
   contract.  Do not attempt it in the same change as 2a/2b.

Acceptance for 4b:

* `long` kernels match the interpreter including `long` overflow/wraparound and
  wide-slot padding.
* Recursive and mutually recursive methods run with compiled callers/callees
  and produce identical results to the interpreter.
* Exception unwinding through compiled frames still reports the interpreter's
  PC/method.
* `test_lifecycle` fairness and quantum accounting hold with nested compiled
  calls.
* AC frame coverage and fps improve measurably; otherwise the extra risk is not
  justified.

Effort: 5 weeks (2 long + 3 calls/returns) plus 20% contingency.

---

## Stage 5 - Fallback and compatibility (1.5 weeks)

**Goal:** ship the JIT as an opt-in feature that cannot break a title.

### Files

* `third_party/nano-j2me-src/src/port/libretro/nj_port_libretro.c`
  * add a libretro option `nano_j2me_jit` (`disabled`/`enabled`), default
    `disabled` on BB10; read it in `lr_port_init()`.
  * the option must be restart-scoped, like `nano_j2me_deterministic`
    (`nj_port_libretro.c:1629-1633`, `:3456-3461`).
* `third_party/nano-j2me-src/src/core/nj_jit.c` / `include/nj2me/nj_jit.h`
  * on `code_alloc`/`code_commit` failure, set a VM-level disabled state and
    fall back to the interpreter (the existing allocation backoff already
    does much of this; make the user-visible behavior explicit).
  * on repeated guard faults at a site, keep it refused (already
    `nj_jit.c:719-725`).
* `third_party/nano-j2me-src/include/nj2me/nj_config.h`
  * BB10 build default stays `NJ_ENABLE_JIT=0`; the option is compile-time
    enabled only in the JIT build.
  * `NJ_JIT_ARM_IDIV`/`NJ_JIT_ARM_VFP` are build-time facts; a runtime CPU
    without IDIV must decline division blocks, not execute undefined
    instructions.
* `bb10-mrp/tools/build_nano_j2me.sh`
  * document `JIT=1`; keep `JIT=0` default.
* `third_party/nano-j2me-src/docs/JIT.md`
  * add an ARMv7 section: supported opcodes, limitations (no calls/returns,
    no long/FP in the baseline), QNX executable-memory notes, cache-flush
    ordering, how to read stats, how to disable.

### Acceptance

* Default build unchanged: `NJ_ENABLE_JIT=0`, no new source, no RAM cost.
* JIT build with option off is observationally identical to the interpreter.
* Option on: `bench.jar`/`jitperf`/corpus pass; option can be turned off
  without reinstalling.
* `code_alloc` failure, `code_commit` failure, `mprotect` failure and a
  CPU without IDIV all result in interpreted execution, not a crash.
* `bash tools/check_no_statics.sh` passes for the JIT build.
* A one-page user note explains that the JIT helps some titles and can be
  slower on call-heavy ones; default off is deliberate.

Effort: 1.5 weeks.

---

## Smallest end-to-end prototype (2-3 weeks)

This is the recommended first milestone.  It proves the two riskiest things at
once: QNX executable memory and a real block entering from the interpreter.

### Step A - raw QNX code page (Stage 1, ~3 days)

Write `tests/qnx_code_mem_probe.c`:

```c
/* pseudo-code */
p = mmap(NULL, 4096, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANON, -1, 0);
/* ARM: movw r0,#0x1234 ; bx lr */
words[0] = 0xe3010234; /* movw r0,#0x1234 */
words[1] = 0xe12fff1e; /* bx lr */
msync(p, 4096, MS_SYNC|MS_INVALIDATE_ICACHE);
mprotect(p, 4096, PROT_READ|PROT_EXEC);
__builtin___clear_cache((char*)p, (char*)p + 4096);
fn = (int (*)(void))p;
assert(fn() == 0x1234);
```

Then rewrite the constant, commit again, call again, and assert the new value.
This is the whole platform risk in ~100 lines.

### Step B - one compiled block in the runtime (Stage 2a subset, ~1.5 weeks)

1. Add the libretro code hooks from Stage 1.
2. Add a minimal `nj_jit_armv7.c` that handles only:
   `iload`, `iconst`, `iadd`, `istore`, and exits at the first unsupported
   opcode.  It still emits the full `nj_jit_block` metadata (one exit, zero
   faults, no loop).
3. Add `tests/jitprobe/JitProbe.java`:

```java
public class JitProbe extends MIDlet {
    static int add1(int x) { int y = x + 1; return y; }
    public void startApp() {
        int v = add1(41);
        System.out.println("JITPROBE=" + v);
        notifyDestroyed();
    }
}
```

Typical bytecode at `pc=0`: `iload_0`, `iconst_1`, `iadd`, `istore_1`,
`iload_1`, `ireturn` (javac may elide the local store/load, which only shortens
the block).  With `NJ_JIT_MIN_BLOCK_INSNS=1` and `NJ_JIT_MAX_BLOCK_INSNS=8`, the
block compiles the supported prefix and exits at `ireturn`; the interpreter
performs the return.

4. Enable `NJ_ENABLE_JIT=1` in the BB10 build and run on the Q10.

### Step C - byte-equivalence validation

Use three independent comparisons:

1. **Program output:** `JITPROBE=42` in both JIT-off and JIT-on runs.
2. **Instruction count:** `vm->insns` equal in both runs, as `test_engine`
   requires (`docs/JIT.md:781-805`).
3. **Frame bytes:** after `add1` returns, dump the caller's operand stack and
   `add1`'s locals; compare byte-for-byte between the two runs.  The existing
   `tests/test_jit_armv7.c` pattern (complete frame comparison against an
   independent C oracle) is the model.  If the fixture is run through the
   libretro harness, also compare the final frame CRC and the full log.

Optional negative test: set `NJ_JIT_MIN_BLOCK_INSNS=1` and run
`hardening_malformed.jar`; a malformed method must still fail at the same
exception, not crash.

### Prototype acceptance

* Raw code page works on the Q10 from the core's process.
* `executed_blocks > 0`, `native_bytecodes > 0`, `faults == 0`,
  `code_bytes` within budget.
* `JITPROBE=42`, `vm->insns` equal, frame bytes equal, no leak.
* If any of these fail, do not start Stage 2b; debug the ABI/commit path first.

Effort: 2-3 weeks (3 days platform probe + 1.5 weeks minimal backend + 2-3
days integration/validation).

---

## File-change map (summary)

| File | Stage | Change |
|---|---|---|
| `third_party/nano-j2me-src/src/port/libretro/nj_port_libretro.c` | 1, 5 | code_alloc/commit/free; JIT option |
| `bb10-mrp/tests/qnx_code_mem_probe.c` | 1 | new standalone QNX probe |
| `bb10-mrp/tools/build_qnx_code_mem_probe.sh` | 1 | new build/run helper |
| `third_party/nano-j2me-src/include/nj2me/nj_config.h` | 2a, 5 | ARM32 host detection, ARM knobs |
| `third_party/nano-j2me-src/src/core/nj_jit_armv7.c` | 2a, 2b, 4 | new backend |
| `third_party/nano-j2me-src/src/core/nj_jit.c` | 2a, 4 | backend mapping; optional chaining |
| `third_party/nano-j2me-src/CMakeLists.txt` | 2a, 2b | source/test registration |
| `third_party/nano-j2me-src/tests/test_jit_armv7.c` | 2a, 2b, 3 | new encoder/execution tests |
| `third_party/nano-j2me-src/tools/check_jit_armv7.sh` | 2a, 3 | new validation script |
| `third_party/nano-j2me-src/tests/test_jit.c` | 2a | host-conditional test branches |
| `bb10-mrp/tests/jitprobe/JitProbe.java` | 3 / prototype | minimal block fixture |
| `bb10-mrp/tools/run_q10_jit_ab.sh` | 3 | on-device A/B harness |
| `bb10-mrp/tools/build_nano_j2me.sh` | 2a, 5 | opt-in JIT build |
| `third_party/nano-j2me-src/docs/JIT.md` | 5 | ARMv7 documentation |
| `third_party/nano-j2me-src/docs/NANO_J2ME_PORT.md` | 0, 4 | Q10 measurements and verdict |

Do **not** change `NJ_ENABLE_JIT`'s global default.  Keep the default build's
zero-cost property (`docs/JIT.md:492-496`, `:1032-1035`).

---

## Test and acceptance matrix

| Gate | Command | Pass condition |
|---|---|---|
| Encoder-only | `tools/check_jit_armv7.sh --encoding-only` | all generated words match reference; no execution needed |
| Generated-code execution | `tools/check_jit_armv7.sh --require-execution` | qemu-arm/on-device blocks match C oracle |
| VM dispatch/limits | `ctest -R 'test_jit|test_jit_armv7'` | stack/divisor guards, capacity, teardown |
| Engine equivalence | `./test_engine tests/fixtures/bench.jar` | full log, `insns`, `native_calls`, released blocks equal |
| Lifecycle/fairness | `ctest -R test_lifecycle` | two-thread fairness with JIT |
| Kernel performance | `tests/test_jit_perf` / `jitperf.jar` | checksums equal; speedup targets; fallback <5% |
| Real-game replay | `tools/run_q10_jit_ab.sh` | frame CRC + log identical over 30 min; no faults/leaks |
| Malformed input | `hardening_malformed.jar` with JIT on | same exception, no crash |
| Static-state gate | `bash tools/check_no_statics.sh` | no writable statics in JIT build |
| Default build | `cmake ... -DNJ_ENABLE_JIT=0 && ctest` | unchanged behavior/size |

---

## Main risks and mitigations

| Risk | Mitigation |
|---|---|
| W^X/sandbox rejects executable pages | Stage 1 probe first; fall back to RWX or disable; do not ship a broken default |
| I-cache flush wrong | rewrite-same-page test; flush before/after mprotect; run twice; add DSB/ISB if needed |
| ABI corruption | callee-saved push/pop, 8-byte SP, no r9, ARM-vs-Thumb bit; frame-byte tests |
| Division traps/undefined | guard zero and `INT_MIN/-1`; config `NJ_JIT_ARM_IDIV`; decline if absent |
| Fault rewind off by one | test every fault at every stack depth; pin zero-completion faults |
| GC reference in register | blocks are leaves, no allocation/calls; do not add helpers without rooting |
| Call-heavy titles get slower | measure coverage first; default off; per-title option; Stage 4b calls |
| Code-cache/I-cache thrash | small cache first, 4-way, readmission backoff, measure evictions |
| Old GCC/toolchain quirks | emit raw words, no reliance on compiler for target code; host encode tests |
| On-device debugging | `ntoarm-gdb`/qconn, probe-only mode, one-entry cache, block dumps, remote logs |

---

## Definition of done

A shippable ARMv7 JIT is done when:

1. The Q10 runs `bench.jar`, `jitperf.jar`, AC, Bounce and 1945 with JIT on and
   off, producing identical logs/frame CRCs and zero faults.
2. `jitperf` shows the expected covered-code speedup and the real titles show a
   measured, reproducible end-to-end gain (or an explicit decision to leave the
   option off for that title).
3. Default builds remain byte-identical and zero-cost; JIT is opt-in.
4. Code memory, metadata and cache eviction are bounded and fully reclaimed.
5. `docs/JIT.md` and `docs/NANO_J2ME_PORT.md` state the measured Q10 numbers,
   the coverage and the limitations (calls, `long`, FP, monitors).
