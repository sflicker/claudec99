# ARM64/macOS Backend Roadmap

## Overview

Add Apple M1 (ARM64/AArch64) support to ClaudeC99 in three sequential goals:

1. **Phase 0A** — Build and run the compiler binary itself on macOS ARM64 (native host)
2. **Phase 0B** — Add an `x86_64-macos` cross-compile target so the ARM64-hosted compiler generates x86-64 Mach-O binaries that run under Rosetta 2 (minimal change to existing codegen)
3. **Phases 1–10** — Build the native ARM64 backend incrementally, unlocking test categories at each phase

The front-end (lexer, parser, AST, optimizer, preprocessor) is pure C99 standard library. It needs **no changes** for any of this work.

---

## Phase 0A — Build the Compiler on macOS ARM64 ✅ Stage 178

**Goal:** `bin/ccompiler` builds and runs on macOS ARM64.

The compiler source uses only standard C99 headers (`stdio.h`, `stdlib.h`, `string.h`,
`ctype.h`, `limits.h`, `setjmp.h`, `stdarg.h`, `stddef.h`, `time.h`, `errno.h`) — no
Linux-specific headers. Expected to build with zero or minimal changes:

```
cmake -S . -B build
cmake --build build
```

Work items:
- Verify `CMakeLists.txt` works with Apple Clang; fix any flag incompatibilities
- Fix any warnings Apple Clang raises that GCC does not (`-Wall -Wextra -pedantic`)
- Verify `bin/ccompiler` runs and produces `.asm` output for a test file

The generated assembly is still x86-64 Linux NASM at this point — it cannot be
assembled on macOS yet. The compiler binary itself is now native ARM64.

**Tests unlocked:** `print_tokens/`, `print_ast/`, `invalid/` suites (front-end only,
no assembly step), and integration tests with `.error` files (compile-error checks).

---

## Phase 0B — x86-64 Mach-O Cross-Compile Target ✅ Stage 179

**Goal:** ARM64-hosted compiler emits x86-64 Mach-O binaries that run under Rosetta 2.

This is a surface-level target variant — same x86-64 instructions and register model,
different symbol conventions and assembler invocation.

### Differences: ELF64 (Linux) vs Mach-O64 (macOS)

| Aspect              | Linux (current)         | macOS (new)                        |
|---------------------|-------------------------|------------------------------------|
| C symbol prefix     | `main`, `printf`        | `_main`, `_printf`                 |
| Assemble command    | `nasm -f elf64`         | `nasm -f macho64`                  |
| Link command        | `gcc -no-pie foo.o -o`  | `clang -arch x86_64 foo.o -o`      |
| Static data ref     | `[rel varname]`         | `[rel _varname]` (with underscore) |
| Uninit globals      | `section .bss; resb N`  | same (NASM macho64 supports it)    |
| DWARF               | NASM `%line` directives | same                               |

### Implementation

- Add `TARGET_X86_64_LINUX`, `TARGET_X86_64_MACOS`, `TARGET_ARM64_MACOS` to a new
  `include/target.h`
- Add `--target=x86_64-macos` / `--target=arm64-macos` flags to `compiler.c`; auto-detect
  host platform (`uname -s`/`uname -m`) when flag is omitted
- In `codegen.c`: conditionalize symbol emission — when target is `X86_64_MACOS`, prefix
  all C-visible names with `_`
- Update `build.sh` to use `nasm -f macho64` and `clang -arch x86_64` on macOS
- Pass `--target` through to the compiler in `build.sh`

**Tests unlocked:** All existing valid/integration run tests via Rosetta 2. This path
serves as a correctness baseline while the native ARM64 backend is built.

---

## Phase 0C — macOS-Aware Test Infrastructure ✅ Stage 180

**Goal:** Test runners detect platform, select the right assembler/linker, and support
progressive ARM64 test enablement.

### Test suite categories by what they require

| Suite                        | Requires backend | Requires binary execution | Status on macOS day one      |
|------------------------------|------------------|--------------------------|------------------------------|
| `print_tokens/`              | No               | No                       | Works immediately            |
| `print_ast/`                 | No               | No                       | Works immediately            |
| `invalid/`                   | No               | No                       | Works immediately            |
| `print_asm/`                 | Yes (text check) | No                       | Phase 0B+; needs ARM64 expected files for Phase 1+ |
| Compile-error `integration/` | No               | No                       | Works immediately            |
| `valid/`                     | Yes              | Yes                      | Phase 0B (Rosetta) or Phase 1+ (ARM64 native) |
| Run-requiring `integration/` | Yes              | Yes                      | Same as above                |

### Changes to test runners

- Detect platform: `uname -s` / `uname -m` to identify `Darwin arm64`
- On macOS: replace `nasm -f elf64` with `nasm -f macho64`; replace `gcc -no-pie` with
  `clang -arch x86_64` (Phase 0B path) or `clang -arch arm64` (ARM64 backend path)
- Add `TARGET` env var (`x86_64-macos`, `arm64-macos`) so runners invoke the compiler
  with `--target $TARGET`
- Add `ARM64_TIER` env var (0–10) that controls which `test/valid/` subdirectories are
  included for ARM64 backend testing — the runner skips categories beyond the current tier
- Keep the existing Linux path unchanged

**Stage 180 scope (see `docs/stages/ClaudeC99-spec-stage-180-macos-test-infrastructure.md`):**
- Adds: shared `test/lib/platform.sh` (`TARGET`, `NASM_FMT`, `LINK_CMD`, portable
  `run_timeout` — macOS has no `timeout`); `print_asm` pinned to `--target=x86_64-linux`;
  target-dependent predefined macros (`__APPLE__`/`__MACH__` vs `__linux__`/`__unix__`);
  `__APPLE__` branches in `test/include` `stdio.h`/`errno.h`; macOS self-host via `build.sh`.
- Defers: `ARM64_TIER` gating to Stage 181 (no ARM64 backend to exercise yet; tier 1
  "simple `statements/`" does not match the tree — `test/valid/statements/` holds only
  6 switch tests).
- Also added during implementation: Mach-O GOT access for `extern` data objects
  (dylib data such as `__stdoutp` is not RIP-reachable). Result: 2163/2163 portable
  tests and C0→C1→C2 self-host pass on macOS ARM64 via Rosetta 2.

### Tier-to-category mapping

| Tier | Newly unlocked `test/valid/` categories                              |
|------|----------------------------------------------------------------------|
| 1    | Manifest-listed `return <literal>` programs (`test/valid/arm64_tiers.txt`) |
| 2    | Manifest-listed `arithmetic/`, `assignment/`, `expressions/` files (68 entries) |
| 3    | Phase ≤3 files from all of `test/valid` (366 entries; see Stage 183 spec) |
| 4    | Phase-4 files from all of `test/valid` (65 entries; see Stage 184 spec) |
| 5    | Phase-5 files from all of `test/valid` (60 entries; see Stage 185 spec) |
| 6    | Phase-6a files from all of `test/valid` (209 entries; see Stage 186 spec) |
| 7    | Phase 6b: structs, unions, function pointers, string literals        |
| 8    | `chars/`, `casting/`, `bitwise/`                                     |
| 9    | `floating_point/`                                                    |
| 10   | `varargs/`, `stdlib/`                                                |
| 11   | `enums/`, `typedefs/`, `unions/`, `misc/`, `preprocessor/`, full `integration/` |

Since Stage 181 this mapping is enforced by the manifest `test/valid/arm64_tiers.txt`
(`<tier> <file-or-dir>` lines). Each phase adds its tier's entries as it lands. Under
`TARGET=arm64-macos` the `integration/` suite is skipped entirely until tier 11.

---

## Phase 1 — ARM64 Codegen Skeleton ✅ Stage 181

**New files:** `src/codegen_arm64.c`, `include/codegen_arm64.h`

**Goal:** Compile `int main(void) { return 0; }` to a working native ARM64 binary.

A `CodeGenArm64` struct mirrors `CodeGen` but substitutes ARM64-specific fields.

### Key decisions

**Symbol prefix:** Mach-O requires a leading underscore on all C names
(`main` → `_main`, `printf` → `_printf`).

**Sections:** `.text`, `.data`, `.section __TEXT,__cstring` — not NASM `section`.
Data directives: `.byte`, `.short`, `.long`, `.quad`, `.asciz` (not `db`/`dw`/`dd`/`dq`).

**Frame layout (AAPCS64):**
```
stp x29, x30, [sp, #-N]!    ; save frame pointer + link register, grow stack
mov x29, sp                  ; set frame pointer
; locals addressed as [x29, #-offset]
; stack size N must be a multiple of 16
ldp x29, x30, [sp], #N      ; epilogue: restore and shrink stack
ret
```

**Assemble/link:** `clang -arch arm64 foo.s -o foo`

**Tests unlocked:** `ARM64_TIER=1` — the `return <literal>` programs listed in
`test/valid/arm64_tiers.txt`.

**Stage 181 scope (see `docs/stages/ClaudeC99-spec-stage-181-arm64-skeleton.md`):**
- `src/codegen_arm64.c` / `include/codegen_arm64.h`; `--target=arm64-macos` emits `<name>.s`
  (Apple/GNU syntax, assembled and linked with `clang -arch arm64`).
- `ARM64_TIER` gating (deferred from Phase 0C) uses a manifest, `test/valid/arm64_tiers.txt`
  (`<tier> <file-or-dir>` lines), instead of a hardcoded directory table, because tier 1
  cannot be a whole directory. `test/lib/platform.sh` gains `ASM_EXT`, `assemble` and
  `arm64_tier_includes`.
- `arm64-macos` predefines `__aarch64__`/`__arm64__` (not `__x86_64__`). macOS auto-detect
  stays `x86_64-macos` until Phase 10.
- Result: `CodeGenArm64` is a minimal independent struct (`output` only), and later phases
  add fields as needed. Phase 1 accepts only a function body that is a single
  `return <integer literal 0..65535>`, and rejects anything else with
  `arm64-macos: <construct> not yet supported`. `TARGET=arm64-macos` tier 1 passes 5/5
  natively (the first native Apple Silicon binaries). The default macOS suite passes
  2166/2166, and the C0→C1→C2 self-host passes on macOS.

---

## Phase 2 — Integer Arithmetic and Local Variables ✅ Stage 182

**Goal:** Compile arithmetic expressions and local variable reads/writes.

### Instruction mapping

| Operation      | ARM64                                              |
|----------------|----------------------------------------------------|
| add / sub      | `add x0, x1, x2` or `add x0, x1, #imm`            |
| multiply       | `mul x0, x1, x2`                                   |
| signed divide  | `sdiv x0, x1, x2`                                  |
| remainder      | `sdiv x2, x0, x1` then `msub x0, x2, x1, x0`      |
| negate         | `neg x0, x1`                                       |
| bitwise NOT    | `mvn x0, x1`                                       |
| AND / OR / XOR | `and` / `orr` / `eor`                              |
| shifts         | `lsl` / `lsr` / `asr`                              |

**Large immediates:** constants that do not fit in a 12-bit immediate need a
`movz`/`movk` sequence. Add an `emit_load_imm()` helper that selects the right form
based on the constant value.

**Local variable access:** `ldr x0, [x29, #-8]` / `str x0, [x29, #-8]`.

**Tests unlocked:** `ARM64_TIER=2` — `arithmetic/`, `assignment/`, `expressions/`.

**Stage 182 scope (see `docs/stages/ClaudeC99-spec-stage-182-arm64-arithmetic-locals.md`):**
- Signed `int`/`long` locals (pre-scanned frame slots, scope stack for nested blocks and
  shadowing), `+ - * / %`, `& | ^ << >>`, unary `- ~ +`, assignment (compound forms come
  pre-lowered from the parser), `++`/`--`, comma, `movz`/`movk` constants, and an
  epilogue label (implicit `return 0` from `main`). Expressions use stack-machine
  evaluation: result in `w0`/`x0`, operands pushed with `str x0, [sp, #-16]!`.
- Tier 2 is **file-level, not whole directories**. AST analysis found only 65 of the 166
  tests in these three directories use Phase 2 constructs. The rest need comparisons
  (Phase 3), calls (Phase 4), pointers, arrays and structs (Phase 6), or char/short/FP
  (Phases 7–8). They join the manifest when those phases land.
- Result: `CodeGenArm64` gains a locals table (`Vec` of `Arm64Local {name, offset,
  is_long, scope_depth}`), the scope depth, the current function's name and return width,
  and the frame size. Every declaration gets its own slot (int 4 bytes, long 8 bytes),
  and the frame is rounded up to 16. Frames above 4095 bytes are rejected. Slots deeper
  than 256 bytes are addressed through `sub x9, x29, #off`, because the `ldur`/`stur`
  forms only reach -256. Comparisons, logical operators, unsigned types and literals,
  `char`/`short`, pointers, globals, parameters and calls are rejected with specific
  `not yet supported` phrases. The Stage 181 literal-range error is gone. The manifest
  gains 68 tier-2 entries (64 existing tests and 4 new ones). `TARGET=arm64-macos
  ARM64_TIER=2` passes 73/73 natively (73 of 1293 tests in scope), and tier 1 still
  passes 5/5. The default macOS suite passes 2170/2170, and Linux-target `.asm` is
  byte-identical to Stage 181 (1706 sources, 0 differences). The C0→C1→C2 self-host
  passes on macOS, and the self-hosted C2 also passes tier 2 at 73/73.

---

## Phase 3 — Comparisons and Control Flow ✅ Stage 183

**Goal:** Compile if/else, while, for, do-while, break, continue, switch, goto.

- Comparison: `cmp x0, x1` then `cset x0, eq` (or `ne`/`lt`/`le`/`gt`/`ge`/`lo`/`hi`)
- Conditional branch: `b.eq`, `b.ne`, `b.lt`, `b.le`, `b.gt`, `b.ge` to labels
- Unconditional: `b label`
- Local labels: `L_else_0:` etc. (Mach-O `L`-prefixed labels are non-exported)
- Short-circuit zero/non-zero: `cbz x0, label` / `cbnz x0, label`

**Tests unlocked:** `ARM64_TIER=3` — `comparisons/`, `control_flow/`, full `statements/`.

**Stage 183 scope (see `docs/stages/ClaudeC99-spec-stage-183-arm64-control-flow.md`):**
- Comparisons (`cmp` + `cset`), short-circuit `&&`/`||`, `!`, `?:` (each branch
  converted to the result width), `if`/`while`/`do`/`for` (`cbz`/`cbnz` on the
  condition, no branch fusion), `break`/`continue` through a jump stack, `switch` as a
  compare chain straight from `w0`/`x0` (nothing spilled), and `goto`/labels
  (`L<func>_usr_<name>`). Internal labels are `L<n>_<kind>`, which cannot collide
  with `L<func>_epilogue` because C identifiers cannot start with a digit. The frame
  pre-scan now descends every statement child.
- **Tier 3 is drawn from all of `test/valid`, not only these directories.** AST
  classification of every program found 199 Phase-2-only tests outside the Stage 182
  set. All 199 already pass natively. Another 163 tests need Phase 3. With 4 new
  tests, that is 366 tier-3 entries, 439 tests in scope in total. The x86-only
  macro tests `test_pp_predef_x86_64_ifdef` and `test_target_platform_macros` are
  never ARM64 entries.
- Planning found two pre-existing **x86** bugs: a 64-bit `case` value is truncated
  in `cmp`, and the `int` branch of a mixed-width `?:` is not sign-extended. They
  are written up in `docs/defects/ClaudeC99-defect-2-…` for a follow-up x86 stage,
  and Stage 183 leaves x86 byte-identical.
- Result: `CodeGenArm64` gains a translation-unit-wide `label_count`, a jump stack
  (`Arm64Jump {break_label, continue_label}`, where a switch pushes `continue_label =
  -1`), a switch stack (`Arm64Switch` holding a `Vec` of `Arm64SwitchLabel {node,
  label}` and a `default_label`), and a per-function `user_labels` table.
  `arm64_emit_load_imm` takes a destination register, so switch dispatch can load
  case values outside 0..4095 into `w1`/`x1`. The Stage 182 `comparison operator`,
  `logical operator` and `logical not operator` rejections are gone. All 366 tier-3
  entries pass; none were removed under the unexpected-failure rule.
  `TARGET=arm64-macos ARM64_TIER=3` passes 439/439 natively (439 of 1297 in scope),
  and tiers 2 and 1 still pass 73/73 and 5/5. The default macOS suite passes
  2174/2174. The integration test `test_arm64_skeleton_asm` used a comparison as its
  "not yet supported" probe; it now uses a `double` local (Phase 8), so the probe
  stays valid through Phase 7. The Linux-target `.asm` byte-identity check against
  Stage 182 was **skipped** this stage. Only `src/codegen_arm64.c` changed among the
  code generators. The C0→C1→C2 self-host passes on macOS, and the self-hosted C2
  also passes tier 3 at 439/439.

---

## Phase 4 — Functions and Calls ✅ Stage 184

**Goal:** Compile multi-parameter functions and direct calls. (Indirect calls moved to
Phase 6 by Stage 184.)

### AAPCS64 calling convention

- Integer args: `x0`–`x7` (first 8); overflow args on stack
- Float args: `v0`–`v7` (first 8); overflow args on stack
- Return value: `x0` (integer), `v0` (float/double)
- Callee-saved: `x19`–`x28`, `x29` (frame pointer), `x30` (link register)
- `x30` must be saved in every non-leaf function (the `stp x29, x30` prologue handles this)
- **Stack must be 16-byte aligned at every `bl` instruction** — Apple Silicon enforces this

### Call sequences

- Direct call: `bl _funcname`
- Indirect (function pointer): `blr x0`
- Stack overflow args: pushed right-to-left below the caller's frame before `bl`

**Tests unlocked:** `ARM64_TIER=4` — `functions/`.

**Stage 184 scope (see `docs/stages/ClaudeC99-spec-stage-184-arm64-functions-calls.md`):**
- `int`/`long` parameters (any number; slots allocated before the body's
  declarations and stored from `w<n>`/`x<n>` in the prologue), `void` functions and
  `return;`, and direct calls (`bl _name`) to local and external functions. Arguments
  are pushed left to right on the stack machine, converted to the callee's prototype
  types, and then loaded into `x0`–`x7`. The call's value has the callee's return
  width. Block-scope function declarations emit nothing. Calls to variadic functions
  (Phase 9) and non-`int`/`long` parameter or return types are rejected.
- **Apple packs stack arguments by natural size and alignment**, not one 8-byte slot
  each (checked with Apple clang: `int`s at +0 and +4, then a `long` at +8). The
  outgoing area is rounded up to 16 bytes.
- **Indirect calls move to Phase 6.** They need a pointer-typed callee value, which
  arrives with pointers.
- Tier 4 is drawn from all of `test/valid`: 61 existing tests (40 in `functions/`)
  whose only blocker is Phase 4, plus 4 new tests, for 65 entries and 504 tests in
  scope. Left out: the two variadic-definition tests (they call a variadic function,
  Phase 9) and `stdlib/test_time_time` (pointer parameter, Phase 6).
- The parser does not check `void` results; the x86 backend does, in `codegen.c`.
  The ARM64 backend repeats its three checks with the same messages.
- Result: `CodeGenArm64` gains `tu`, used by `arm64_find_function` (the first
  translation-unit declaration, as in x86). `arm64_stack_arg_offset` gives the Apple
  packing for both sides of a call: the callee reads stack parameters from
  `[x29, #16 + off]` through `w10`/`x10`, and the caller reserves the packed area
  below its pushed arguments, copies the stack arguments in, loads `x0`–`x7` and
  releases everything after the `bl`. Calls whose argument area exceeds 4095 bytes are
  rejected. The Stage 182 `function parameter`, `function call`, `void return type`
  and `return without a value` rejections are gone. All 65 tier-4 entries pass; none
  were removed under the unexpected-failure rule. `TARGET=arm64-macos ARM64_TIER=4`
  passes 504/504 natively (504 of 1301 in scope), and tiers 3, 2 and 1 still pass
  439/439, 73/73 and 5/5. The default macOS suite passes 2178/2178. Only
  `src/codegen_arm64.c` changed among the code generators. Linux-target `.asm` from
  the Stage 184 C2 is byte-identical to the Stage 183 C2's, apart from `__TIME__`.
  The C0→C1→C2 self-host passes on macOS, and the self-hosted C2 also passes tier 4
  at 504/504.

---

## Phase 5 — Global Variables and Static Locals ✅ Stage 185

**Goal:** Compile file-scope objects and block-scope statics: reads, writes and
`++`/`--`. (String literals moved to Phase 6 by Stage 185.)

Mach-O has no RIP-relative `[rel symbol]` syntax. A symbol is reached with a
page-relative pair. The load or store folds the page offset in, and the address
itself is formed with `add` only when it is needed (Phase 6):

```
adrp x9, _varname@PAGE              ; page address
ldr  w0, [x9, _varname@PAGEOFF]     ; or str; x0 for long
```

An object that is only declared `extern` (defined in another object or a dylib)
goes through the GOT:

```
adrp x9, _varname@GOTPAGE
ldr  x9, [x9, _varname@GOTPAGEOFF]  ; address of the object
ldr  w0, [x9]
```

### Data layout

| Data                     | Mach-O directive                                          |
|--------------------------|-----------------------------------------------------------|
| Initialized objects      | `.section __DATA,__data`, `.p2align`, `.long`/`.quad`     |
| Uninitialized objects    | `.zerofill __DATA,__bss,_x,size,align` (clang's `-fno-common` default, not `.comm`) |
| Block-scope statics      | Local symbol `_<func>.<name>.<n>`, same sections          |

**Tests unlocked:** `ARM64_TIER=5` — global and static `declarations/`.

**Stage 185 scope (see `docs/stages/ClaudeC99-spec-stage-185-arm64-globals-static-locals.md`):**
- File-scope `int`/`long`/`long long` objects: initialized, tentative, `static`,
  `extern` and declaration lists. A pre-pass merges repeated declarations of one
  name. Block-scope statics take constant-expression initializers, evaluated like
  the x86 `eval_const_init`, with the same error messages. All data is emitted
  after the last function, and `extern`-only objects use the GOT.
- **String literals move to Phase 6.** A string literal is a `char` array that
  decays to a pointer, and no test uses one without pointers (Phase 6) or `char`
  (Phase 7). Of the 741 tests left after tier 5, 92 use string literals: 3 in
  Phase 6, 72 in Phase 7 and 17 in Phase 9.
- Tier 5 is drawn from all of `test/valid`: 52 tests whose only blocker is
  Phase 5, 4 Phase-4 tests that the Stage 184 analysis missed (three are `static`
  functions), and 4 new tests, for 60 entries and 564 tests in scope.
- Planning found a pre-existing **x86** bug: `++`/`--` on a `long` computes in 32
  bits (`add eax, 1` then `movsxd`). See the open items.
- Result: `Arm64Local` gains `symbol` (NULL for a frame slot) and `via_got`, and
  `CodeGenArm64` gains `globals` (one `Arm64Local` per file-scope object) and
  `statics` (`Arm64Static` records, emitted after the last function: initialized
  objects first, then `.zerofill`). Lookup tries locals and parameters first, then
  globals, so a parameter or local shadows a global. One access helper emits the
  frame-slot, `@PAGE`/`@PAGEOFF` or GOT sequence for reads, assignment, compound
  assignment and `++`/`--`. The Stage 182 `global variable` and `static local
  variable` rejections are gone. All 60 tier-5 entries pass; none were removed
  under the unexpected-failure rule. `TARGET=arm64-macos ARM64_TIER=5` passes
  564/564 natively (564 of 1305 in scope), and tiers 4, 3, 2 and 1 still pass
  504/504, 439/439, 73/73 and 5/5. The default macOS suite passes 2182/2182. Only
  `src/codegen_arm64.c` changed among the code generators.
- The first self-host run failed at C0→C1: ClaudeC99 cannot parse a cast to a
  typedef name followed by `**` (`(ASTNode **)`). The new code was changed to rely
  on implicit `void *` conversion instead (`7403a55`); the parser gap is an open
  item. The second run passed, and the self-hosted C2 also passes tier 5 at
  564/564. Linux-target `.asm` from the Stage 185 C2 is byte-identical to the Stage
  184 C2's, apart from `__DATE__`/`__TIME__` and the 4 new tests.

---

## Phase 6a — Pointers and Arrays (Stage 186)

**Goal:** Compile pointer and array objects (locals, parameters, return values,
globals, statics), `&`, `*` and `[]`, pointer arithmetic, difference and
comparison, `++`/`--` on pointers, multi-dimensional arrays with initializer lists,
array-to-pointer decay, `sizeof`, and address constants in static initializers.

An expression's value stays in `w0` (int) or `x0` (long, pointer); an array used as
a value leaves its address in `x0`. `arm64_addr` computes an lvalue's address:

| Lvalue | Code |
|--------|------|
| Frame-slot variable | `sub x0, x29, #off` |
| Symbol in this file | `adrp x0, _x@PAGE` then `add x0, x0, _x@PAGEOFF` |
| `extern`-only symbol | `adrp x0, _x@GOTPAGE` then `ldr x0, [x0, _x@GOTPAGEOFF]` |
| `*p` | the value of `p` |
| `a[i]` | `decay(a)` pushed; index evaluated (`sxtw x0, w0` if `int`), scaled; popped into `x1`; `add x0, x1, x0` |

Scaling by `n` bytes is `lsl x0, x0, #k` when `n == 2^k`, otherwise `mov x9, #n`
then `mul x0, x0, x9`. Loads and stores then go through `[x0]` (`ldr w0`/`ldr x0`)
at the accessed type's width.

**Tests unlocked:** `ARM64_TIER=6` — pointer- and array-only programs from all of
`test/valid`.

**Stage 186 scope (see `docs/stages/ClaudeC99-spec-stage-186-arm64-pointers-arrays.md`):**
- **Phase 6 is split.** AST analysis of the 742 programs outside the manifest found
  328 that need only Phase 6 features: 217 pointers and arrays only, 80 pointers and
  arrays plus structs or unions, 17 structs or unions only, and 14 function pointers.
  Pointers and arrays come first because the rest builds on their addressing model,
  expression types and object layout. Structs, unions, function pointers and string
  literals move to Phase 6b.
- Expression types come from a new `arm64_expr_type`, which replaces
  `arm64_expr_is_long` as the source of truth. Scalar variables keep the Stage 185
  direct access, so tiers 1–5 ARM64 output is unchanged.
- Pointer relational compares use unsigned condition codes (`lo`/`ls`/`hi`/`hs`), and
  pointer difference divides by the element size. `sizeof` is a signed `long` on ARM64
  until Phase 7.
- Static initializers allow integer constants, `0`, `&x`, `&a[k]` and array names,
  emitted as `.quad _x+off`.
- Tier 6 is drawn from all of `test/valid`: 205 existing tests plus 4 new ones, for
  209 entries and 776 tests in scope. Left out: 9 tests that declare function-pointer
  objects (Phase 6b) and `stdlib/test_calloc__0` (unsigned `size_t` parameters,
  Phase 7).

---

## Phase 6b — Structs, Unions, Function Pointers and Strings (Stage 187)

**Goal:** Compile struct and union objects, member access, indirect calls through
function pointers (moved here from Phase 4 by Stage 184), and string literals (moved
here from Phase 5 by Stage 185).

- Struct and union layout: fixed positive offsets, same as x86-64 (no ABI difference
  for structs in memory on ARM64); `.` and `->`; struct copy
- Compound literals and designated initializers
- Structs passed and returned by value under the Apple ABI: up to 16 bytes in
  `x0`/`x1`, larger by hidden pointer, with `x8` holding the address for a returned
  struct
- Indirect call: function address via `adrp`/`add` (`_f@PAGE`/`_f@PAGEOFF`), then
  `blr x<n>`
- String literals: `.section __TEXT,__cstring,cstring_literals` plus `.asciz`, with
  the address loaded by `adrp`/`add`

**Tests unlocked:** `ARM64_TIER=7` — struct, union, function-pointer and string
programs.

---

## Phase 7 — Type-Width Loads and Sign Extension

**Goal:** Correctly load/store `char`, `short`, `int`, `long`, pointers at their natural widths.

ARM64 has explicit-width load/store for all sizes. Writing a `w` register
(32-bit view of `x`) automatically zero-extends to the full 64-bit `x` register.

| C type    | Unsigned load  | Sign-extending load | Store    |
|-----------|----------------|---------------------|----------|
| `char`    | `ldrb w0, [x1]`| `ldrsb x0, [x1]`    | `strb w0`|
| `short`   | `ldrh w0, [x1]`| `ldrsh x0, [x1]`    | `strh w0`|
| `int`     | `ldr w0, [x1]` | `ldrsw x0, [x1]`    | `str w0` |
| `long`/ptr| `ldr x0, [x1]` | —                   | `str x0` |

**Tests unlocked:** `ARM64_TIER=8` — `chars/`, `casting/`, `bitwise/`.

---

## Phase 8 — Float and Double

**Goal:** Compile float/double arithmetic, comparisons, and conversions.

ARM64 floating-point uses NEON/VFP registers: `s0`–`s31` (float), `d0`–`d31` (double).

- Float args/return: `v0`–`v7` (via `s0`–`s7` / `d0`–`d7`), not `x0`–`x7`
- Arithmetic: `fadd s0, s1, s2`, `fsub`, `fmul`, `fdiv`
- Compare: `fcmp s0, s1` then `b.eq`/`b.ne` etc.
- Load/store: `ldr s0, [x29, #-4]`, `ldr d0, [x29, #-8]`
- Integer ↔ float: `scvtf d0, x0` (int→double), `fcvtzs x0, d0` (double→int, truncate)
- Float ↔ double: `fcvt s0, d0` (double→float), `fcvt d0, s0` (float→double)

**Note:** The peephole optimizer (`-O2`) is x86-64 specific text-pattern matching. On the
ARM64 backend, `-O2` is a no-op until a separate ARM64 peephole pass is added later.

**Tests unlocked:** `ARM64_TIER=9` — `floating_point/`.

---

## Phase 9 — Variadic Functions

**Goal:** Compile `printf`, `scanf`, and user-defined variadic functions.

Apple's ARM64 ABI simplifies `va_list`: it is essentially a `char *` pointing to the
next argument on the stack. Named args occupy `x0`–`x7` / `v0`–`v7`; overflow args are
on the stack in memory. This is significantly simpler than the x86-64 register save area
model (no `reg_save_area`, `gp_offset`, `fp_offset`, 176-byte save area).

The `va_start` / `va_arg` / `va_end` macro expansion in the preamble must be reworked
for the ARM64 ABI. External variadic calls (`printf`, `scanf`) use `bl _printf` etc.
with args in `x0`–`x7` / `v0`–`v7` as normal.

**Tests unlocked:** `ARM64_TIER=10` — `varargs/`, `stdlib/`.

---

## Phase 10 — Full Test Suite and Self-Host

**Goal:** All test categories pass on ARM64; compiler bootstraps itself.

Set `ARM64_TIER=11` and run the full suite including `enums/`, `typedefs/`, `unions/`,
`misc/`, `preprocessor/`, and all `integration/` run tests. Fix any remaining gaps.

Then run the C0→C1→C2 self-hosting bootstrap with the ARM64 backend:
- Compile all compiler source files using itself with `--target arm64-macos`
- Assemble with `clang -arch arm64`
- Link and verify output matches the Clang-built baseline

---

## Implementation Progress

Each phase has a spec document in `docs/stages/` and is checked off here when both
spec and implementation are committed.

| Phase | Stage | Key deliverable                                      | Test tier unlocked                            | Done |
|-------|-------|------------------------------------------------------|-----------------------------------------------|------|
| 0A    | 178   | Compiler binary runs natively on M1                  | `print_tokens/`, `print_ast/`, `invalid/`     | [x]  |
| 0B    | 179   | `x86_64-macos` target, Rosetta 2 execution           | All existing tests via Rosetta                | [x]  |
| 0C    | 180   | macOS-aware test runners, macOS stub headers         | Infrastructure only                           | [x]  |
| 1     | 181   | ARM64 skeleton + `ARM64_TIER` gating                 | Tier 1 — simple return                        | [x]  |
| 2     | 182   | Arithmetic, local variables                          | Tier 2 — arithmetic/assignment/expressions    | [x]  |
| 3     | 183   | Control flow                                         | Tier 3 — comparisons/control_flow             | [x]  |
| 4     | 184   | Functions and calls                                  | Tier 4 — functions                            | [x]  |
| 5     | 185   | Globals, static locals                               | Tier 5 — declarations                         | [x]  |
| 6a    | 186   | Pointers, arrays                                     | Tier 6 — pointer/array programs               | [ ]  |
| 6b    | 187   | Structs, unions, function pointers, string literals  | Tier 7 — structs/funcptrs/strings             | [ ]  |
| 7     | 188   | Type-width loads, sign extension                     | Tier 8 — chars/casting/bitwise                | [ ]  |
| 8     | 189   | Float and double                                     | Tier 9 — floating_point                       | [ ]  |
| 9     | 190   | Variadic functions, printf                           | Tier 10 — varargs/stdlib                      | [ ]  |
| 10    | 191   | Full test suite + ARM64 self-host                    | Tier 11 — complete                            | [ ]  |

**Next up:** Phase 6a (stage 186) — pointers and arrays (spec: `docs/stages/ClaudeC99-spec-stage-186-arm64-pointers-arrays.md`).

### Open items (as of Stage 185)

- **Linux self-host pending.** Stages 180–185 were self-hosted on macOS ARM64 only.
  For stages 180–182, 184 and 185, Linux-target `.asm` was verified byte-identical to
  the previous stage instead. That check was skipped for Stage 183.
- **Typedef pointer-to-pointer casts don't parse.** ClaudeC99 rejects a cast such as
  `(ASTNode **)x` with `expected expression, got ')'`, while `(const char **)x`
  works. Found by the Stage 185 self-host; compiler sources avoid the form until the
  parser is fixed.
- **Duplicate test names.** `test_sizeof_int__4.c` exists in both `misc/` and
  `expressions/`, so a flat per-name `.asm` comparison directory keeps only one.
- **Host-dependent x86 output — resolved.** Self-hosted compilers used to emit
  `mov eax, 4294967295` for `test_enum_const_expr_complement__0` where an
  AppleClang-built one emits `mov eax, -1`. After the defect 2/3 fixes the 185.01
  self-hosted C2 matches C0, so this was a self-miscompilation, not a host effect.
- **Skeleton-test probe.** `test_arm64_skeleton_asm` checks the "not yet supported"
  path with a `double` local. Move it to a still-rejected construct (e.g. varargs)
  when Phase 8 lands.
- **Error line numbers off by ~5.** Compile errors in both backends report lines about
  5 too high (e.g. `file.c:7` for line 2), likely from the injected preamble.
- **macOS `ld` warnings (harmless).** `pointer not aligned`: data pointer tables are not
  8-byte aligned. `no platform load command`: NASM Mach-O objects lack
  `LC_BUILD_VERSION`.
- **`bin/cc99`** has no macOS/ARM64 support yet.
- **Unsigned function return types are not recorded.** The parser does not mark a
  function node as unsigned, so the ARM64 backend cannot reject `unsigned` return types.
  This is harmless for now, because the int → long conversion is a sign extension either
  way. It needs a parser field by Phase 7.
- **x86 defects 2 and 3 fixed** (version `00.03.01850100`): 64-bit `case` values
  outside the imm32 range, mixed-width `?:` sign extension, and `++`/`--` on a
  `long` variable computing in 32 bits. Their tests are in tiers 3 and 5. See
  `docs/defects/`.
- **ARM64 frame limit.** Frames above 4095 bytes (the `sub sp, sp, #imm` range) are
  rejected. Large arrays will need a multi-instruction `sub`; no tier-6 candidate
  needs one.
- **No pointer diagnostics on ARM64.** The ARM64 backend does not repeat x86's
  pointer-compatibility diagnostics; `test/invalid` runs only on x86.
- **`sizeof` is signed on ARM64.** It is a signed `long` until Phase 7 (x86 makes it
  an unsigned `long`).

The Rosetta 2 path (Phase 0B) gives a fully working compiler on M1 with no new ISA
work, acting as a correctness baseline while the native ARM64 backend is built phase
by phase.
