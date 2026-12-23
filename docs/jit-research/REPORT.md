# ARMv7 / Q10 JIT feasibility report

Scope: assess whether the nano_j2me baseline block JIT can be extended with an
ARMv7 backend and whether that can realistically deliver 2-4x on integer-heavy
game loops.  Target: BlackBerry Q10, 32-bit ARMv7 Krait (2 cores, 1.5 GHz,
VFPv3-D16, no NEON), QNX Neutrino, `qcc -Vgcc_ntoarmv7le` (GCC 4.6.3,
`-march=armv7-a -mfpu=vfpv3-d16 -mfloat-abi=softfp -mthumb`).

Labels used below: **[V]** verified from source/headers/toolchain output;
**[A]** assumption or estimate that must be measured on the device.

Paths are relative to `bb10-mrp/` except `bb10-nanocoat/...`, which is the
sibling toolchain directory (`../bb10-nanocoat/...` from `bb10-mrp/`).

---

## 0. Bottom line

* The existing JIT is a **bounded block compiler integrated into the
  interpreter**, not a method JIT.  `nj_jit.c` owns heat maps, the code cache,
  probe/execute and the deoptimisation contract; a backend only implements
  `nj_<arch>_compile()` and `nj_<arch>_analyze()` over a small block ABI.
  More than 90% of `nj_jit.c` is host-independent; the new work is roughly one
  encoder file plus configuration, port hooks and tests.
* The ARMv7 backend cannot be a line-by-line port of ARM64: 16 GPRs instead of
  31, ARM/Thumb-2 mode choice, condition-code and rotated-immediate encoding,
  AAPCS callee-saved/8-byte-stack rules, 32-bit `nj_ref` and a different
  `nj_object` header layout all differ.  It should take its **control-flow and
  fault/exit scaffolding from `nj_jit_arm64.c`** and its **32-bit field/array
  and slot semantics from `nj_jit_rv32.c`**.
* QNX provides the required primitives: anonymous `mmap`, `mprotect`,
  `PROT_EXEC`, and `msync(..., MS_INVALIDATE_ICACHE)`.  GCC 4.6.3 lowers
  `__builtin___clear_cache()` to `__clear_cache`, which in this toolchain is a
  call to `msync(start, len, MS_INVALIDATE_ICACHE)` **[V]**.  There is no
  `cacheflush.h` and no `__ARM_NR_cacheflush` in the target headers **[V]**.
  The BB10 app sandbox permits executable mappings in at least one existing
  project path (RWX mapping in `vmrp-miyooflip/backend_native_arm.c:311-313`),
  but that is not proof that the signed nano_j2me core can use RX pages; the
  on-device prototype is mandatory.
* **Verdict on the speed claim:** 2-4x is realistic for a *single hot integer
  loop that fits in one block and runs for many iterations*.  For a whole
  title such as Assassin's Creed, a baseline block JIT that still leaves calls,
  returns, `long`, allocation and monitors interpreted is more likely to give
  **1.3-2.0x end-to-end** (about 8-12 fps from today's ~6 fps).  Reaching
  2.5-3.5x needs a second phase: calls/returns, `long` arithmetic, block
  chaining and better coverage.  4x end-to-end is not credible without that
  second phase.
* Effort: **9-10 engineer-weeks** for a working, tested MVP (port hooks +
  integer/field/array block backend + harness), **18-22 engineer-weeks** for a
  shippable, tuned, default-off feature with fallback and corpus validation
  (23-27 if calls/returns and `long` are added).  This matches the existing
  project note "months of work"
  (`docs/NANO_J2ME_PORT.md:270-273`).

---

## 1. How the existing baseline JIT works

### 1.1 It is an interpreter-integrated block compiler

The execution-engine seam is `nj_exec()` in `src/core/nj_engine.c`; the JIT
installs an engine whose `run()` is `jit_run()`.  Crucially, `jit_run()` simply
calls `nj_interp_run()` (`src/core/nj_jit.c:150-160`).  Native blocks are
entered from inside the interpreter's dispatch loop, not by a separate
method-at-a-time JIT loop.

The interpreter probes at block-start boundaries:

* `nj_jit_method_probe_mask()` returns a conservative 32-bit PC mask
  (`src/core/nj_jit.c:514-529`).
* `NJ_JIT_REFRESH()` / `NJ_JIT_AT_BOUNDARY()` / `NJ_TRY_JIT()` in
  `src/core/nj_interp.c:1706-1745`; entry is at `:1801-1806`.
* Cold sites are metadata-only; compilation happens only after the interpreter
  has published exact `pc`/`sp` and instruction count (`SAVE()` at
  `src/core/nj_interp.c:1341-1354`, probe macro at `:1711-1729`).
* Sparse probing means straight-line interpreted code pays no probe; probes
  occur at method entry, activation start/resume, and after every opcode that
  can end a block (`docs/JIT.md:238-268`).

This is important for planning: adding an ARMv7 backend does **not** require a
new engine, scheduler integration, or method-entry hook.  It is a new encoder
behind the existing probe/execute path.

### 1.2 Block selection and heat

One 16-bit cell per bytecode offset lives in a per-method map
(`src/core/nj_jit.c:24-42`, `:56-95`):

* `0x0000..0x3FFF` heat;
* `0x4000` refused;
* `0x5000..0x5FFF` recently evicted / readmission countdown;
* `0x6000|insns` analysed and ready to compile;
* `0x8000|slot` compiled, low 10 bits index the code cache.

The current method is cached (`cur_method`, `cur_map`) so the steady-state probe
is a pointer compare plus one array load (`src/core/nj_jit.c:335-387`).  The
code cache is bounded: default 64 entries, 2 ways, per-VM
(`include/nj2me/nj_config.h:698-703`).  Each entry stores
`(method, pc, code, block metadata)` (`src/core/nj_jit.c:49-54`).  Eviction
frees the code and clears the site's cell; method-map recycling drops metadata
only, and a later compile reuses surviving code (`src/core/nj_jit.c:414-511`,
`docs/JIT.md:283-313`).

### 1.3 Block ABI and deoptimisation contract

A block is a leaf function:

```c
nj_u4 block(nj_value *incoming_sp, nj_value *locals, nj_u4 budget);
```

(`src/core/nj_jit_internal.h:68-74`).  It only touches frame slots and
caller-saved registers; it never calls, allocates, throws, yields or changes
Java frames.  Return word:

```
success:  (completed << NJ_JIT_EXIT_SHIFT) | exit_index
fault:    NJ_JIT_FAULT_BIT | (fault_index << 24) | completed
```

(`src/core/nj_jit_internal.h:76-81`).  `completed` is the number of Java
bytecodes finished, never more than `budget`.  `exits[]` carries
`(pc_off, sp_delta)`; `faults[]` carries the faulting bytecode offset and the
operand-stack depth before it (`src/core/nj_jit_internal.h:44-66`).  The C
caller in `nj_jit_execute()` rewinds `*pc` and `*sp` and returns `completed`;
the interpreter re-executes the faulting bytecode, so the Java exception class,
message and PC are exactly the interpreter's (`src/core/nj_jit.c:675-747`).

A block can have at most `NJ_JIT_MAX_FAULTS` guarded operations (default 12) and
`NJ_JIT_MAX_EXITS` exits (default 4).  A block that would exceed either ends
before the next instruction.  A fault with `completed == 0` pins the site
refused, avoiding compile/fault churn (`src/core/nj_jit.c:719-725`).

**Register/stack mapping:** there is no persistent register allocator.  Java
locals and operands live in `nj_frame` slots; `incoming_sp` points at the first
operand slot and `locals` at slot 0, both as arrays of 8-byte `nj_value`.
A bytecode at operand depth `d` addresses `incoming_sp + d*8`; a local `n`
addresses `locals + n*8`.  Registers hold transient values only, and every
result is stored back to the frame slot.  RV32 optionally caches two registers
(`NJ_JIT_RV32_REG_CACHE`, `src/core/nj_jit_rv32.c:50-60`, `:110-240`); ARM64
does not.  ARMv7 v1 should start without a cache, then consider one in Stage 4.

### 1.4 What stays in the interpreter

Current ARM64 lowering (and the same block contract) leaves these interpreted
(`docs/JIT.md:113-116`, `:141-154`, `:172-197`):

* `invoke*` and all `*return` forms (calls and returns);
* `long`/`double` arithmetic and conversions;
* allocation (`new`, `newarray`, `multianewarray`);
* monitors (`monitorenter`/`monitorexit`);
* `athrow`, exception handlers, `tableswitch`/`lookupswitch`;
* String/Class constants and unresolved fields;
* non-`int` array accesses and static fields on ARM64 (RV32 has more coverage).

Every unsupported opcode ends the block; the interpreter executes it and may
enter another compiled block at the next boundary.  There is no mid-method
deopt: all Java values stay in `nj_frame` slots, and registers are transient
(`docs/JIT.md:845-851`).

### 1.5 Threading, memory lifecycle and safepoints

* Java threads are green/cooperative; one OS thread runs the VM at a time
  (`docs/JIT.md:688-698`).  There are no locks in `nj_jit.c`; the code cache is
  touched only from the interpreter thread.  A native called from Java can
  re-enter `nj_exec()` on the same thread; the block cache is re-entered only
  after the nested run returns, so no concurrent mutation occurs.
* Executable memory is owned by the **port**, not the VM allocator:
  `code_alloc`, `code_commit`, `code_free` (`include/nj2me/nj_port.h:482-512`).
  `code_alloc` returns writable memory; `code_commit` must synchronise the
  instruction cache and, on W^X systems, flip pages to executable; `code_free`
  releases them.  `nj_jit_disable()` frees every live entry
  (`src/core/nj_jit.c:196-209`).  Code memory is not part of VM heap
  accounting.
* A block has no safepoint except the loop budget check.  A loop block keeps
  its own completed counter and checks `budget - completed >= window size` at
  the loop head (`docs/JIT.md:199-236`).  Blocks cannot allocate, call or take a
  monitor, so GC/monitor/exception safepoints are not crossed.
* A block's references are only live in frame slots, which GC scans
  conservatively (`docs/JIT.md:552-579`, `:671-686`).  Registers are not roots
  and must not hold a reference across a safepoint; the baseline design avoids
  this by construction.

### 1.6 How much of `nj_jit.c` is host-independent?

Almost all of it.  The only host-specific parts are:

* include of the backend symbols and engine name: `src/core/nj_jit.c:108-121`;
* the `#if NJ_JIT_HOST_SUPPORTED` compile gate around `jit_flush`,
  `jit_run`, `jit_destroy`, and the compile/cache/probe bodies
  (`src/core/nj_jit.c:137-169`, `:228-512`).

The backend interface is exactly two functions per architecture:

```c
int nj_<arch>_compile(nj_vm *vm, const nj_method *m, nj_u4 pc,
                      nj_u1 *buf, nj_size capacity, nj_jit_block *out);
int nj_<arch>_analyze(nj_vm *vm, const nj_method *m, nj_u4 pc,
                      nj_jit_block *out);
```

(`src/core/nj_jit_internal.h:87-102`).  The rest of the backend file is a
private encoder.  For ARMv7 this means one new file of roughly 1,400-1,800
lines, not a new execution engine.

---

## 2. What an ARMv7 backend must implement that ARM64 cannot provide

### 2.1 Register file and AAPCS

ARMv7 has 16 GPRs: `r0-r12`, `sp` (r13), `lr` (r14), `pc` (r15).  AAPCS:

* arguments in `r0-r3`, return value in `r0`;
* `r4-r11` are callee-saved; `r12` (IP) and `r3` are caller-saved scratch;
* `r9` is platform-specific in some ABIs; avoid it for portability;
* `sp` must be 8-byte aligned at a public interface;
* VFP: `d8-d15` (== `s16-s31`) are callee-saved; `d0-d7` (== `s0-s15`) are
  caller-saved; `FPSCR` control bits must be preserved if changed.

The ARM64 backend uses `x0-x5` plus `x9-x13` and never touches the native
stack (`src/core/nj_jit_arm64.c:1-38`, `:43-52`).  ARMv7 does not have enough
caller-saved registers for field/array code, so the block must use some
callee-saved registers and save them.  A practical v1 map:

| register | use |
|---|---|
| `r0` | `incoming_sp` argument (never clobbered) |
| `r1` | `locals` argument (never clobbered) |
| `r2` | `budget` argument (loop check only) |
| `r3` | completed bytecode counter (only when the block has branches) |
| `r4` | value / lhs |
| `r5` | value / rhs |
| `r6` | base / address |
| `r7` | index / scratch |
| `r8` | second scratch / long low word later |
| `r12` | short-lived scratch |

Prologue/epilogue: `push {r4-r8, lr}` (6 words = 24 bytes, preserving 8-byte
alignment) and `pop {r4-r8, pc}`.  `r3` and `r12` need no save.  Using five
callee-saved registers is a deliberate trade: it costs one push/pop per block
but avoids reloading every Java value from the frame for each operation.

**Contract consequence (important):** the current written contract says a
block "uses caller-saved registers" and "never changes the native stack"
(`src/core/nj_jit_internal.h:9-10`, `docs/JIT.md:201-204`).  ARMv7 has only
`r0-r3` and `r12` caller-saved, which is not enough for field/array
addressing plus the completed counter.  The practical choices are:

1. **Balanced callee-saved use (recommended).**  Push `r4-r8`/`lr`, execute,
   restore on every exit including fault stubs.  The C caller never observes
   the temporary `sp`, so behavior is unchanged, but the *documented*
   invariant must be amended to "caller-saved, or callee-saved registers saved
   and restored; native `sp` and `lr` are unchanged on return".  The ARMv7
   test must assert `sp`, `r4-r11` and `lr` are restored.
2. **Caller-saved-only.**  Use only `r0-r3`/`r12` and reload operands from
   frame slots more often.  This preserves the letter of the old contract but
   is slower and makes field/array lowering awkward.

This is a documentation/contract change, not a `nj_jit.c` logic change; the C
entry/exit path does not inspect the native stack.  It should be reviewed with
the existing contract tests.  All exits, including fault stubs, must go through
the same epilogue; `sp` must be 8-byte aligned on return for signal
handlers/unwinders.

### 2.2 ARM vs Thumb-2

The C toolchain is Thumb-2 by default **[V]**, but generated code is just
bytes; the backend may emit either mode.  Recommendation for v1: **emit ARM
(A32)**, not Thumb-2.

Reasons:

* every instruction is one 32-bit word, so the writer/fixup logic is simple;
* every data-processing instruction has a 4-bit condition field, which makes
  guards and branches direct (no IT blocks);
* branches are word-aligned and have a large range (`B`/`B.cond` encode a
  signed 24-bit word offset, +/-32 MiB; blocks are <=2 KiB);
* literal pools, 16/32-bit interworking and IT-state rules disappear.

Thumb-2 would reduce code size by roughly 20-30% **[A]**, which matters for
Krait's small L1 I-cache, but it makes conditional execution, immediate
encoding and branch fixups more complex.  Plan Thumb-2 as an optional second emitter
(`NJ_JIT_ARM_THUMB=1`) after ARM works.

Interworking is legal and cheap: C code is Thumb, the block is ARM.  A C call
through a function pointer uses `BLX` and switches state; `bx lr` returns to
the Thumb caller because `lr` bit 0 is set.  If the backend ever emits Thumb,
the stored code pointer must have bit 0 set (or the caller must `orr` it)
because ARMv7 uses the low address bit to select Thumb.  ARM64 has no such bit.

### 2.3 Condition codes and flags

ARMv7 has the classic 4-bit condition field and the APSR flags.  Use `cmp`
followed by `b<cond>` for integer comparisons; use `tst` for bit tests.  A
guard is e.g. `cmp r6, #0; beq fault_stub`.  The block may clobber APSR freely:
AAPCS does not preserve condition flags across calls, and the only calls are
the C caller's entry/exit.

ARM64 uses `cbz`/`tbz` and `b.cond` with a different encoding; none of that is
reusable.  The *policy* of guards and fault stubs is reusable, the encodings
are not.

### 2.4 Immediate and address encoding

ARMv7 data-processing immediates are 8 bits rotated right by an even amount;
arbitrary 32-bit constants need `movw`/`movt` (ARMv7).  Examples:

* `mov r4, #imm8` for small values;
* `movw r4, #lo16; movt r4, #hi16` for 32-bit constants;
* `add/sub r4, r5, #imm8_rot` for small offsets;
* `ldr/str r4, [r6, #imm12]` for offsets 0..4095;
* `ldr/str r4, [r6, r7, lsl #3]` for slot-indexed accesses (shift 0..31 is
  allowed in the register-offset form);
* larger offsets (local index up to 65534 * 8 = 524 KB) need a materialised
  offset in a register and `add`/`ldr [base, offset_reg]`.

ARM64's `movz/movk` and scaled 12-bit `ldr/str` forms are different, and the
ARM64 backend's `a64_address()` helper (`src/core/nj_jit_arm64.c:119-146`)
cannot be reused.  Field offsets are small and usually fit `imm12`; local
indices and stack deltas do not always.

### 2.5 VFP

The Q10 has VFPv3-D16 (16 double registers, no NEON) **[V from qcc output:
`-mfpu=vfpv3-d16`]**.  Java `float`/`double` arithmetic is optional for v1:

* `float`/`double` **bit copies** and constants can use integer `ldr/str` and
  `movw/movt`, exactly as RV32 does.
* Arithmetic (`fadd`, `fsub`, `fmul`, `fdiv`, `fneg`) needs VFP, `vmov`
  transfers, and FPSCR control (round-to-nearest-even, no flush-to-zero,
  default NaN off).  FPSCR is global to the thread; save/restore it around a
  block that modifies it, as ARM64 does with FPCR
  (`src/core/nj_jit_arm64.c:333-352`).
* VFP `d8-d15` are callee-saved.  If the emitter uses only `d0-d7`/`s0-s15`, no
  VFP save is needed; if it needs 64-bit temporaries beyond that, it must save
  `d8-d15`.
* ARMv7 VFP does not have NEON; do not emit NEON.  `NJ_JIT_ARM_VFP=0` for v1
  keeps float/double arithmetic interpreted and removes a large correctness
  surface.  This is acceptable because the target workload is integer-heavy.

### 2.6 Stack alignment, calls and returns

The block performs no calls.  `invoke*` and `*return` are block terminators;
the interpreter's `interp_invoke()` and `DO_RETURN` handle frame push/pop
(`docs/JIT.md:580-604`).  Therefore:

* no AAPCS call sequence, argument marshalling or `blx` to natives is needed;
* no `r0-r3` argument setup at exits;
* no Java frame is created by native code;
* stack alignment only has to be preserved across the block, which the
  `push {r4-r8, lr}` prologue does.  This is the balanced callee-saved
  deviation from the ARM64 "never changes SP" wording discussed in §2.1.

A future method-level JIT (direct calls from compiled code) would need the
`interp_invoke()` hook described in `docs/JIT.md:822-831`, plus frame-transfer
rules in both directions (`docs/JIT.md:833-851`).  That is a separate,
higher-risk project and should not be part of the first ARMv7 backend.

### 2.7 Exception and safepoint boundaries

The block has no exception handlers and no safepoints other than the loop
budget check.  All potentially throwing operations are guarded before their
first side effect:

* null receiver (`cmp base, #0` -> fault);
* array kind (`ldrb kind` vs `NJ_OBJ_ARRAY`), length and element flags;
* zero divisor and `INT_MIN / -1`;
* static field class state (`nj_class.state != NJ_CLASS_READY` -> fault), as
  RV32 does (`src/core/nj_jit_rv32.c:882-906`).

The fault stub returns the fault word; C rewinds `pc`/`sp`; the interpreter
re-executes that bytecode and raises the Java exception.  This is the same
contract as ARM64/RV32 and is the main reason a baseline JIT is safe without a
verifier.

`athrow`, exception-handler edges, monitors and allocation are not compiled;
they end the block and run in the interpreter.  There are no stack maps and no
mid-method deopt.

### 2.8 Endianness and frame layout

The target is little-endian ARMv7 (`armle-v7`) **[V from toolchain]**.  All
generated words are written as explicit little-endian bytes, as the existing
encoders do (`src/core/nj_jit_arm64.c:93-104`, `nj_jit_rv32.c:248-272`).

`nj_value` is 8 bytes on both RV32 and ARMv7 (`include/nj2me/nj_types.h:133-141`).
The 32-bit `nj_object` header is:

```
offset 0:  nj_class *cls
offset 4:  union { bytes/refs/raw/mirror }
offset 8:  nj_u4 length
offset 12: nj_u4 size
offset 16: nj_u1 kind
offset 17: nj_u1 mark
offset 18: nj_u2 aflags
```

(`include/nj2me/nj_types.h:117-131`).  RV32 hardcodes these as
`RV_OBJ_DATA=4, RV_OBJ_LENGTH=8, RV_OBJ_KIND=16, RV_OBJ_AFLAGS=18`
(`src/core/nj_jit_rv32.c:40-43`).  ARM64's constants are
`8/16/24/26` (`src/core/nj_jit_arm64.c:49-51`) and are **wrong for ARMv7**.
Use `offsetof()` or the RV32 constants, and add a static assertion that
`sizeof(nj_value) == 8` and `sizeof(nj_ref) == 4`.

Slot semantics that must match the interpreter exactly:

* references and `int`/`float` occupy the low 32 bits of a slot; the upper 32
  bits are not scratch and must be preserved for `istore`/`fstore`-style
  writes (`src/core/nj_jit_rv32.c:959-970`);
* `long`/`double` occupy two consecutive 8-byte slots; the payload is in the
  lower slot and the second slot's low 32 bits are zeroed (`PUSH_W`,
  `src/core/nj_interp.c:1369`; RV32 copies at `nj_jit_rv32.c:980-990`);
* wide stores zero the padding slot's low word, not the whole padding slot
  (`src/core/nj_jit_rv32.c:871-879`).

Use two 32-bit `ldr`/`str` for 64-bit copies rather than `ldrd/strd`: ARMv7
`ldrd/strd` have stricter alignment/atomicity rules than two word accesses and
buy nothing for a slot copy.  Java fields/arrays are naturally aligned in this
runtime, but the block also copies arbitrary operand-stack slots.

### 2.9 Instruction selection details that differ from ARM64

* **Multiply:** `mul r4, r5, r4` (low 32 bits).  `smull`/`umull` for `long`
  later.
* **Divide/remainder:** `sdiv`/`udiv` (ARMv7-A IDIV option).  Krait has it
  **[A]**, but GCC 4.6's default `-march=armv7-a` target does **not** enable
  IDIV: compiling `a / b` with `qcc -marm -O2` produces a call to
  `__aeabi_idiv`, not `sdiv` **[V]**.  Make it an explicit config macro
  (`NJ_JIT_ARM_IDIV`, default 1 for the Q10 build) and decline division blocks
  if 0.  Always guard zero and `INT_MIN / -1` before `sdiv`; ARM `sdiv` does
  not trap on zero, so without a guard the result would silently differ from
  Java.
* **Shifts:** Java masks the shift count to 5 bits; ARM `lsl/lsr/asr` use the
  low 8 bits, so mask the register count with `and r7, r7, #31` unless the
  count is a constant.
* **Narrowing:** `sxtb`, `uxtb`, `sxth`, `uxth` for `i2b`, `i2c`, `i2s`.
* **Field loads:** `ldrsb`/`ldrb`, `ldrsh`/`ldrh`, `ldr` as appropriate;
  reference fields are 4-byte `ldr`.
* **Array addressing:** element size 1/2/4; use `add r6, base, index, lsl #n`
  and `ldr/str` with the resulting address.  Guards must check null, kind,
  length and element flags in the interpreter's order (RV32
  `nj_jit_rv32.c:908-935`).
* **Return word:** build `(completed << 4) | exit` with `lsl` + `orr`/`add`;
  constants fit `movw`.  Fault words need `movw/movt` + `orr` with the live
  counter.
* **Branch fixups:** patch the 24-bit signed word offset in the branch
  instruction.  Because the whole block is <= `NJ_JIT_MAX_CODE_BYTES` (2 KiB),
  range is never a problem; the ARM64 fixup machinery
  (`src/core/nj_jit_arm64.c:218-318`) is a good shape to copy, but the bit
  layout is different.
* **Prologue/epilogue:** `push {r4-r8, lr}` / `pop {r4-r8, pc}`; every exit stub
  must go through the same epilogue.  If VFP is used, add a shared FPSCR
  restore epilogue, like ARM64's (`nj_jit_arm64.c:1303-1307`).

### 2.10 What can be copied from which backend

| concern | copy from | why |
|---|---|---|
| heat/probe/cache/execute/lifecycle | `nj_jit.c` | fully shared |
| block scan, labels, exits, loops, fault metadata | `nj_jit_arm64.c` | same block contract, well-tested structure |
| 32-bit object header, field/array guards, slot preservation | `nj_jit_rv32.c` | same `nj_ref`/`nj_value` width and header layout |
| static field resolution and class-state guard | `nj_jit_rv32.c:882-906` | ARM64 does not implement static fields |
| instruction encodings, prologue/epilogue, immediates | new code | ARMv7-specific |

---

## 3. QNX platform requirements

### 3.1 Executable memory

The port contract is in `include/nj2me/nj_port.h:482-512`: `code_alloc` returns
writable memory aligned to at least 4 bytes; `code_commit` must synchronise the
instruction cache and flip W^X; `code_free` releases it.  The reference POSIX
implementation is `src/port/posix/nj_port_headless.c:315-417`:

```
mmap(NULL, total, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0)
write code
__builtin___clear_cache(p, p+n)
mprotect(base, total, PROT_READ|PROT_EXEC)
...
munmap(base, total)
```

The libretro port currently provides **no** `code_alloc`/`code_commit`/
`code_free`: `lr_port_init()` sets many callbacks but not these
(`src/port/libretro/nj_port_libretro.c:3361-3471`).  So today
`nj_jit_enable()` returns `NJ_ERR_UNSUPPORTED` on the Q10 build
(`src/core/nj_jit.c:176-178`).  Stage 1 of the plan is exactly this gap.

QNX headers **[V]**:

* `sys/mman.h:62-68`: `MAP_SHARED`/`MAP_PRIVATE`/`MAP_PRIVATEANON`;
* `sys/mman.h:91-92`: `MAP_ANON`/`MAP_ANONYMOUS` (0x00080000);
* `sys/mman.h:110-118`: `PROT_READ` (0x100), `PROT_WRITE` (0x200),
  `PROT_EXEC` (0x400), `PROT_NOCACHE`;
* `sys/mman.h:154`: `__PAGESIZE` 0x1000 on ARM;
* `sys/mman.h:200`: `int mprotect(void *, size_t, int)`;
* `sys/mman.h:203`: `int msync(void *, size_t, int)`;
* `sys/mman.h:120-128`: `MS_ASYNC`, `MS_SYNC`, `MS_INVALIDATE`,
  **`MS_INVALIDATE_ICACHE` (0x1000000)**.

There is **no** `cacheflush.h` and no `__ARM_NR_cacheflush` in
`target_10_3_1_995/qnx6/usr/include` **[V: searched the whole include tree]**.
`sys/cache.h` exists but is the driver/cache-library API (`cache_init`,
`CACHE_FLUSH`, `CACHE_INVAL`, lines 91-137); it is not the simple userland
instruction-cache call a JIT wants.

### 3.2 Instruction cache maintenance

The cleanest verified route is `__builtin___clear_cache()`.  Compiling

```c
void f(void *p, unsigned n) { __builtin___clear_cache((char*)p, (char*)p+n); }
```

with `qcc -Vgcc_ntoarmv7le -O2 -S` produces a call to `__clear_cache`
**[V]**.  Linking and disassembling the resulting binary shows:

```
__clear_cache:
    rsb r1, r0, r1          ; length
    mov r2, #0x1000000      ; MS_INVALIDATE_ICACHE
    bl  msync
    bx  lr
```

So GCC 4.6.3's `__clear_cache` is precisely `msync(start, len,
MS_INVALIDATE_ICACHE)` on this toolchain **[V]**.  `msync` is resolved from
`libc.so.3` (the ELF has `NEEDED libc.so.3` and an `msync` PLT slot) **[V]**.

Recommended `code_commit` sequence, to be validated on the device:

```
memcpy(code, bytes, n);
msync(base, total, MS_SYNC | MS_INVALIDATE_ICACHE);  /* clean D + invalidate I */
mprotect(base, total, PROT_READ | PROT_EXEC);        /* W^X flip */
__builtin___clear_cache(code, code+n);               /* belt and braces */
```

`msync` requires a page-aligned range in POSIX; the QNX `__clear_cache`
wrapper passes unaligned `start/len`, so QNX's `msync` evidently accepts
sub-page ranges, but this is worth an explicit on-device test **[A]**.  The
existing `vmrp-miyooflip` QNX path calls `msync(a & ~4095, 4096, MS_SYNC)` for
guest code writes (`backend_native_arm.c:278-282`), which suggests page-aligned
calls are the safer form.  Round the base down and the end up.

If `mprotect(PROT_READ|PROT_EXEC)` fails, two fallbacks:

1. map RWX directly (`PROT_READ|PROT_WRITE|PROT_EXEC`), as
   `vmrp-miyooflip/backend_native_arm.c:311-313` does today; or
2. leave the hooks NULL and stay interpreted.

The first is an explicit security downgrade; the second is the honest
"platform cannot do this" answer described in `nj_port.h:497-500`.

### 3.3 Does the BB10 sandbox allow it?

Evidence: the existing `vmrp-miyooflip` native ARM backend maps
`PROT_READ|PROT_WRITE|PROT_EXEC` anonymously and runs guest ARM code on the
same QNX/BB10 toolchain (`backend_native_arm.c:311-313`).  That is strong
evidence that an app-private executable mapping is allowed on this device
family **[V for that project, A for the signed nano_j2me core]**.  It does not
prove that a signed shared library loaded by RetroArch can use RX pages after
`mprotect`; BB10 may have a per-process W^X policy, a code-signing policy, or a
different behavior for the core than for the standalone VMRP binary.  The
Stage 1 on-device probe is the only way to resolve this.

Also note the QNX `mmap` flags: `MAP_ANON` and `MAP_PRIVATE` are available;
`MAP_NOSYNCFILE` exists (`sys/mman.h:81`) but is not required for anonymous
memory.  `MAP_LAZY`/`MAP_PHYS` are irrelevant.  Use `MAP_PRIVATE|MAP_ANON`.

### 3.4 Thread safety and cache coherence

* The VM is cooperatively scheduled on one OS thread; compiled blocks execute
  on the same thread that wrote them.  No cross-core instruction-cache
  shootdown is needed for the current runtime.
* `nj_jit.c` has no locks and expects the port callbacks not to re-enter Java
  or mutate engines (`nj_port.h:492-496`).  Keep `code_alloc/commit/free`
  callback-only: mmap/mprotect/msync/munmap, no VM calls.
* If the libretro frontend ever calls into the VM from two threads, or if two
  VMs share a port, add a mutex around the code-cache operations.  Today the
  frontend drives `retro_run()` and the VM thread owns execution; there is no
  parallel Java.
* `msync`/`mprotect` themselves are process-wide and thread-safe.  If future
  work lets another core execute generated code, QNX's cache maintenance may
  need an IPI; `MS_INVALIDATE_ICACHE` is the documented mechanism but the
  cross-core behavior is unverified **[A]**.

### 3.5 Toolchain facts that affect the backend

`qcc -Vgcc_ntoarmv7le -v` shows the compiler driver passes:

```
-march=armv7-a -mfpu=vfpv3-d16 -mfloat-abi=softfp -mthumb
```

**[V]**.  This is the C compilation mode.  It does not constrain the JIT's
emitted bytes; the backend can emit ARM despite `-mthumb`.  The ABI is softfp:
float/double arguments are passed in core registers, VFP is available for
arithmetic but the calling convention does not use VFP registers for
arguments.  The block ABI has no FP arguments, so this is irrelevant for v1.

GCC 4.6.3 supports `__builtin___clear_cache`, computed goto, and C99; it does
not have modern `__ARM_FEATURE_*` macros for every ARMv7 extension, so use
explicit config macros rather than compiler feature tests for `sdiv`, VFP and
Thumb.

`ntoarm-gdb` exists in the NDK host tools **[V: `host_10_3_1_12/linux/x86/usr/bin/ntoarm-gdb`]**,
so on-device debugging via `qconn`/gdb is possible; see risks.

---

## 4. Feasibility with numbers

### 4.1 The interpreter gap

Measured Q10 numbers (`docs/NANO_J2ME_PORT.md:237-248`):

* interpreter: ~9 M bytecodes/s on one core at 98% CPU;
* desktop CLI on the same fixture: ~120 M/s;
* Assassin's Creed heavy frame: ~1.5 M bytecodes;
* therefore a heavy AC frame costs ~1.5e6 / 9e6 = 167 ms, i.e. ~6 fps, before
  rendering/audio.

At 1.5 GHz, 9 M/s is ~167 cycles per Java bytecode.  The desktop at 120 M/s on
a ~3.5 GHz core is ~29 cycles/bytecode.  The Q10 interpreter is therefore
~5-6x worse **per clock** than the desktop interpreter.  That is the headroom
a JIT can attack: the interpreter's switch dispatch, Thumb-2 code, old GCC and
memory behavior are expensive on this device.

### 4.2 Native block throughput

Existing steady-state kernel measurements on RV32/ARM64 under QEMU show
whole-loop blocks 6-30x faster than interpretation on tight kernels
(`docs/JIT_PERFORMANCE.md:206-230`).  Those are QEMU wall times, not a Q10
measurement, and real-board results are much more modest
(`docs/JIT_PERFORMANCE.md:17-30`: old JIT was 15% faster on locals, 2x slower on
fields/arrays; `docs/JIT_LOOP_ADMISSION.md:60-73`: later JIT was only 2-6%
faster on 2M-iteration kernels; `docs/JIT_GAME_CACHE.md:47-55`: both tested
games still ran somewhat faster with the JIT disabled).  The System V x86-64
backend was 52-66% slower than the interpreter on the desktop benchmark and
Minecraft generation (`docs/PERFORMANCE.md:3584-3597`), which is the clearest
warning that block-boundary overhead and low coverage can outweigh native
execution.

Use two different numbers:

* **covered code** (a block that runs many iterations without leaving native
  code): 4-8x over the Q10 interpreter is plausible, because the interpreter is
  ~167 cycles/bytecode and a native block should be ~20-50 cycles/bytecode
  including its share of the entry/exit cost.  This is an estimate **[A]**;
  the first on-device `jitperf` run will replace it.
* **whole title**: multiply by coverage.  With coverage `C` and native speedup
  `S`, overall speedup is `1 / ((1-C) + C/S)`.

| coverage C | native S=4 | S=6 | S=8 | S=10 |
|---:|---:|---:|---:|---:|
| 0.20 | 1.11 | 1.15 | 1.18 | 1.19 |
| 0.30 | 1.18 | 1.25 | 1.29 | 1.32 |
| 0.40 | 1.25 | 1.36 | 1.43 | 1.47 |
| 0.50 | 1.33 | 1.50 | 1.60 | 1.67 |
| 0.60 | 1.43 | 1.67 | 1.82 | 1.94 |
| 0.70 | 1.54 | 1.87 | 2.11 | 2.30 |
| 0.80 | 1.67 | 2.14 | 2.50 | 2.86 |
| 0.90 | 1.82 | 2.50 | 3.08 | 3.57 |

The existing bench fixture is deliberately call-heavy: each `work()` iteration
contains three calls, a long multiply-add, an array load and an array store
(`tools/make_bench_jar.sh:30-70`).  The interpreter-only desktop/Q10 bench
therefore cannot show the JIT's best case.  The `jitperf` kernels are the
right measurement for covered-code speed; `bench.jar` and real games measure
coverage.

### 4.3 What the AC frame implies

At 1.5 M bytecodes/frame:

| overall speedup | frame time | fps (bytecode-bound) |
|---:|---:|---:|
| 1.0x | 167 ms | 6.0 |
| 1.3x | 128 ms | 7.8 |
| 1.5x | 111 ms | 9.0 |
| 1.8x | 93 ms | 10.8 |
| 2.0x | 83 ms | 12.0 |
| 2.5x | 67 ms | 15.0 |
| 3.0x | 56 ms | 18.0 |
| 4.0x | 42 ms | 24.0 |

A baseline block JIT that covers only straight-line integer/field/array code
and stops at every call, return, `long`, allocation and monitor is unlikely to
reach 2.5x on AC.  If AC's frame is 40-50% coverable, the table says
1.3-1.6x; if it is 60-70% coverable, 1.7-2.3x.  The 4x column requires ~90%
coverage at 10x native, or ~80% at >15x native—neither is a baseline-block-JIT
outcome.

### 4.4 What a baseline block JIT would and would not cover

Would cover (if ported from RV32 coverage):

* integer constants and locals;
* add/sub/mul/neg, bitwise, shifts, `iinc`;
* `pop`/`dup`/`swap` and simple stack copies;
* conditional branches, `goto`, bounded loops;
* resolved instance fields (`getfield`/`putfield`) for all primitive and
  reference types;
* `getstatic`/`putstatic` with class-state guard;
* `iaload`/`iastore`, `baload`/`bastore`, `caload`/`castore`,
  `saload`/`sastore`, `aaload`, `arraylength`;
* `idiv`/`irem` with zero and `INT_MIN/-1` guards.

Would not cover (stays interpreted):

* every `invoke*` and every `*return` (the biggest coverage loss in real
  titles);
* `long`/`double` arithmetic (common in game physics/score code);
* allocation, monitors, `athrow`, exception handlers;
* `tableswitch`/`lookupswitch`;
* String/Class constants and unresolved CP entries;
* direct calls between compiled methods, inlining, stack maps, mid-method
  deopt.

### 4.5 Verdict

* **2-4x on integer-heavy inner loops:** yes, if the loop body fits in one
  block (<=64 bytecodes, <=12 guarded operations, <=4 exits) and runs for many
  iterations.  This is the case the existing design was tuned for, and the
  QEMU kernel data plus the Q10 interpreter cost support it.
* **2-4x on Assassin's Creed end-to-end:** not with the baseline block JIT
  alone.  Expect 1.3-2.0x, i.e. roughly 8-12 fps.  A second phase adding
  calls/returns, `long`, block chaining and better coverage is required to
  approach 2.5-3.5x; 4x remains unlikely.
* The JIT is still worth doing because the same backend is a prerequisite for
  that second phase, and because a 1.5x improvement on a 6 fps title is
  user-visible.

---

## 5. Risks

### 5.1 Correctness

* **No bytecode verifier.**  The interpreter is the de-facto verifier; compiled
  code inherits the duty to check stack depth, PC bounds, local indices, CP
  bounds, field offsets and array kinds (`docs/JIT.md:646-652`).  A malformed
  JAR must still produce the same `VerifyError`/exception, not memory
  corruption.  The existing RV32 encoder is the best reference for the checks.
* **Fault ordering and side effects.**  Null/array/divisor guards must fire
  before the instruction's first write.  The C rewind uses `pc_off` and
  `sp_delta`; an off-by-one in `delta` changes the Java stack and corrupts the
  frame.  Test every fault at every stack depth.
* **Integer edge cases.**  `INT_MIN / -1`, division by zero, shift masking,
  `i2b/i2c/i2s` sign extension, `baload` sign extension vs `caload` zero
  extension.  ARM `sdiv` does not trap on zero; Java requires
  `ArithmeticException` from the interpreter.
* **Slot preservation.**  `istore`/`fstore` write only 32 bits and must leave
  the high half of the `nj_value` slot untouched; wide stores zero only the
  padding slot's low word.  Getting this wrong creates false GC roots or
  corrupts a neighbouring value.
* **GC roots.**  A reference in a register is not a root.  The block must not
  hold a reference across any operation that could allocate/GC/call; the
  baseline design avoids this because blocks are leaves.  Do not add helper
  calls without a safepoint/rooting design.
* **Monitors/exceptions.**  Do not compile `monitorenter`/`monitorexit` or
  `athrow`; synchronized methods are not implemented in this runtime
  (`docs/JIT.md:654-664`).
* **ABI bugs.**  Callee-saved registers, LR, 8-byte stack alignment, VFP
  d8-d15, `r9` platform use, and Thumb bit 0.  Each is a crash or silent
  corruption that may only appear under interrupt/signal pressure.

### 5.2 Debugging on-device

* The Q10 is remote (SSH/Tailscale); Wi-Fi can drop (`docs/NANO_J2ME_PORT.md:225-235`).
  Keep a USB cable and an offline core copy.
* `ntoarm-gdb` and `qconn` exist, but debugging generated code is harder than C:
  no source lines, no symbols.  Use `NJ_JIT_MODE_PROBE_ONLY` first, then
  execute one block, log `executed_blocks`, `faults`, `code_bytes`, and the
  return word.  Add a debug-only disassembler/dump of emitted words on the
  host, not on the device.
* A wrong block often manifests as SIGILL/SIGSEGV or a hung interpreter.  Run
  with a one-block cache (`NJ_JIT_CACHE_ENTRIES=1`) and `NJ_JIT_MIN_BLOCK_INSNS=1`
  to isolate.
* Old GCC 4.6.3: no modern sanitizers on target.  Host-side encoding tests can
  use a newer compiler and `qemu-arm`; the QNX binary is the final check.

### 5.3 W^X and sandbox

* `mprotect(PROT_READ|PROT_EXEC)` may fail on the signed core; fall back to RWX
  or disable.  RWX weakens security and may be rejected by future OS policy.
* `mmap` with `PROT_EXEC` may be denied even if RWX works, or vice versa.  Test
  both orders on the actual Q10.
* QNX may require `MAP_NOSYNCFILE` or page-aligned `msync`; the prototype must
  test unaligned and page-aligned ranges.

### 5.4 Cache flush cost and correctness

* Every compiled block costs at least one `msync`/`__clear_cache` syscall.
  Startup with hundreds of blocks could add milliseconds to tens of
  milliseconds; repeated eviction/recompilation could be worse.  The existing
  readmission backoff (`src/core/nj_jit.c:21-36`, `:514-529`) helps.
* A missing or wrong flush produces code that runs once and then executes stale
  bytes; this is hard to reproduce and easy to misdiagnose as a logic bug.
  Always call `msync` before `mprotect`, and `__builtin___clear_cache` after.
* On ARMv7, after writing code the architecture also wants a DSB/ISB.  The QNX
  `msync` syscall is expected to provide the barriers; verify with a
  write-then-execute-twice test.  If not, add `__sync_synchronize()` or inline
  `dsb; isb` in `code_commit`.

### 5.5 Code size and I-cache on Krait

* Krait has a small L1 I-cache (16-32 KiB class; exact Q10 value unverified).
  A 64-entry cache with 2 KiB max blocks can reserve 128 KiB; only the hot
  subset fits L1.  Typical blocks are 150-900 bytes in the existing RV32/ARM64
  tests (`docs/JIT_PERFORMANCE.md:262-267`), so the hot set is manageable.
* ARM code is ~20-30% larger than Thumb-2.  If I-cache pressure shows up,
  either lower `NJ_JIT_MAX_BLOCK_INSNS`/`NJ_JIT_CACHE_ENTRIES`, add a Thumb-2
  emitter, or keep hot loops small.
* Compiling many short blocks (the bench's call-heavy loop) has poor
  amortisation: the old board saw only 18.9% of executed bytecodes native and
  a 53% slowdown (`docs/JIT_PERFORMANCE.md:30-35`).  The sparse probing and
  whole-loop defaults fixed much of that, but coverage remains the dominant
  risk.
* Installing the JIT disables the interpreter's superinstruction fusions from
  the first dispatch (`docs/JIT.md:262-267`).  The interpreted fraction of a
  partially covered title therefore gets *slower*; a JIT that covers 30% but
  loses 11% of dispatch count on the other 70% can be a net loss.  Measure
  JIT-on against the best interpreter (superinstructions on, threaded
  dispatch) and consider keeping fusions for interpreted code if the contract
  can be made to allow it.
* Start with a small code cache and `NJ_JIT_MIN_BLOCK_INSNS` tuned on-device;
  do not copy desktop defaults blindly.

### 5.6 Toolchain and build

* `NJ_ENABLE_JIT=1` currently requires `NJ_ENABLE_ENGINE=1`
  (`include/nj2me/nj_config.h:602-611`); the BB10 CMake build defaults both to
  0 (`build/qnx-nano-j2me/CMakeCache.txt:286,326`).  Add an explicit BB10 build
  option, do not change the global default.
* `NJ_THREADED_DISPATCH` currently defaults to 0 for cross builds
  (`CMakeLists.txt:184-188`; cache `:510`).  The Q10 interpreter therefore
  uses the portable switch, while the desktop default is the replicated
  computed-goto body.  This is a confound: part of the 13x desktop/Q10 gap may
  be dispatch mode, not just CPU.  Measure `NJ_THREADED_DISPATCH=1` on the Q10
  before crediting the JIT with the whole gap.
* Any new source file must be added to the root CMake list
  (`CMakeLists.txt:255-258`), the ESP-IDF lists
  (`src/port/esp32/CMakeLists.txt:22-23`,
  `tests/embedded/idf/components/nj2me/CMakeLists.txt:29-31`) and the test
  registrations (`CMakeLists.txt:1073-1092`).  For a BB10-only first cut, a
  compile guard is enough, but the tree convention is to list all backends.

---

## 6. Evidence index

| Claim | Source |
|---|---|
| JIT is an engine that calls `nj_interp_run` | `third_party/nano-j2me-src/src/core/nj_jit.c:150-160` |
| Backend interface | `.../src/core/nj_jit_internal.h:87-102` |
| Block ABI and result words | `.../src/core/nj_jit_internal.h:44-81` |
| Probe/heat/cache | `.../src/core/nj_jit.c:24-95`, `:335-511`, `:531-673` |
| Execute/deopt | `.../src/core/nj_jit.c:675-747` |
| Interpreter probe macros | `.../src/core/nj_interp.c:1706-1745` |
| Quantum/SAVE/RELOAD | `.../src/core/nj_interp.c:1341-1375` |
| Config limits/host gates | `.../include/nj2me/nj_config.h:602-611`, `:696-802` |
| Port executable-memory contract | `.../include/nj2me/nj_port.h:482-512` |
| Reference POSIX code memory | `.../src/port/posix/nj_port_headless.c:315-417` |
| Libretro port has no code hooks | `.../src/port/libretro/nj_port_libretro.c:3361-3471` |
| ARM64 ABI/register choices | `.../src/core/nj_jit_arm64.c:1-52`, `:1199-1332` |
| RV32 field/array 32-bit semantics | `.../src/core/nj_jit_rv32.c:40-43`, `:850-935` |
| `nj_value`/`nj_object` layout | `.../include/nj2me/nj_types.h:117-141` |
| Q10 interpreter and AC frame | `docs/NANO_J2ME_PORT.md:237-248`, `:265-273` |
| QNX mmap/mprotect/msync | `bb10-nanocoat/toolchain/bbndk/target_10_3_1_995/qnx6/usr/include/sys/mman.h:62-128`, `:154`, `:200-203` |
| QNX cache library API | `.../usr/include/sys/cache.h:91-137` |
| Existing QNX RWX mapping | `vmrp-miyooflip/backend_native_arm.c:278-282`, `:311-313` |
| Kernel/JIT board measurements | `third_party/nano-j2me-src/docs/JIT_PERFORMANCE.md:17-35`, `:206-294` |
| Desktop x86-64 JIT was 52-66% slower | `third_party/nano-j2me-src/docs/PERFORMANCE.md:3584-3597` |
| Real-game JIT controls | `.../docs/JIT_GAME_CACHE.md:47-55`, `:100-116` |
| Bench fixture shape | `.../tools/make_bench_jar.sh:30-70` |
| Desktop/cross dispatch default | `.../CMakeLists.txt:172-199`; `build/qnx-nano-j2me/CMakeCache.txt:510` |
| QNX toolchain mode | `qcc -Vgcc_ntoarmv7le -v` output (verified during this research) |
| `__clear_cache` -> `msync(MS_INVALIDATE_ICACHE)` | compiled/disassembled with the same qcc 4.6.3 toolchain (verified during this research) |
| Default `-march=armv7-a` uses `__aeabi_idiv`, not `sdiv` | compiled `a / b` with qcc 4.6.3 `-marm -O2` and inspected the assembly (verified during this research) |
