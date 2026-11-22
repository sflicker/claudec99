# Stage 184 Kickoff: ARM64 Functions and Calls (Phase 4)

## Derived Values

| Item | Value |
|------|-------|
| STAGE_LABEL | stage-184 |
| STAGE_DISPLAY | Stage 184 |
| Spec | `docs/stages/ClaudeC99-spec-stage-184-arm64-functions-calls.md` |
| Backend changed | `include/codegen_arm64.h` (`CodeGenArm64` gains `ASTNode *tu`), `src/codegen_arm64.c` |
| Manifest | `test/valid/arm64_tiers.txt`: new `# Tier 4 — Phase 4 (stage 184)` section, 65 `4 <path>.c` lines |
| Manifest split | 61 existing files (blocked only by Phase 4), 4 new tests |
| New tests | `test/valid/functions/test_ten_int_args__55.c`, `test/valid/functions/test_stack_args_mixed_width__49.c`, `test/valid/functions/test_call_int_arg_to_long_param__1.c`, `test/valid/functions/test_void_func_early_return__42.c` |
| Left out on purpose | `functions/test_variadic_def_fixed_param__42`, `functions/test_variadic_def_two_fixed__3` (Phase 9, variadic calls); `stdlib/test_time_time__1` (Phase 6, pointer parameter) |
| VERSION_STAGE | `01840000` (stage 183 set `01830000`) |
| Expected output | Native `TARGET=arm64-macos ARM64_TIER=4 ./test/valid/run_tests.sh`: 504 of 1301 in scope, 504/504 passing; `ARM64_TIER=3` still 439/439; `ARM64_TIER=2` still 73/73; `ARM64_TIER=1` still 5/5; Linux `.asm` byte-identical to stage 183 for all test sources; x86 output unchanged; default macOS suite 2178 (2174 + 4 new valid); macOS self-host C0→C1→C2 passes; Linux self-host recorded as pending |

## 1. Spec Summary

Stage 184 is Phase 4 of the ARM64/macOS roadmap. It extends the `arm64-macos` backend from single-function integer code with control flow (Stage 183) to multi-function programs. Stage 183 remains the baseline for everything not listed here.

Supported in this stage (in addition to Stage 183):

- **Definitions:** any number of `int`/`long`/`long long` parameters (`const` allowed), including parameters beyond the eighth. Return type `int`, `long`, `long long` or `void`. `static`, `extern` and `inline` functions.
- **Calls:** direct calls by name (`AST_FUNCTION_CALL`) to a function defined in the translation unit or only declared (external, e.g. `labs`, `exit`). Any number of arguments, nested calls, calls in conditions, initializers and other expressions, recursion.
- **Arguments:** converted to the callee's parameter type when the callee has a prototype; passed at their own width otherwise.
- **Returns:** `return;` in any function. A call's value has the callee's return width.
- **Declarations:** block-scope function declarations (they reach the backend as an empty `AST_TYPEDEF_DECL` statement) emit nothing.

Still rejected with `error: arm64-macos: <construct> not yet supported`: variadic calls (Phase 9); non-`int`/`long`/`long long` parameter types in a definition or a called prototype, such as `pointer parameter type` (Phase 6), `char parameter type` (Phase 7), `unsigned parameter type` (Phase 7), `floating-point parameter type` (Phase 8), `struct parameter type` (Phase 6); a call whose return type (the call node's `decl_type`) is not `int`/`long`/`long long`/`void`, `<kind> return type`; globals, `static`/`extern` locals and string literals (Phase 5); pointers, arrays, structs, unions, `&`, `*`, `sizeof`, initializer lists, compound literals and indirect calls `AST_INDIRECT_CALL` (Phase 6); `char`/`short`/`unsigned`, unsigned and character literals, casts (Phase 7); floating point (Phase 8); varargs (Phase 9).

The Stage 183 rejections `function parameter`, `function call`, `void return type` and `return without a value` are removed. The statement-level `typedef` rejection is removed as well, so block-scope typedefs and block-scope function declarations (both `AST_TYPEDEF_DECL` statements) become no-ops.

The x86 targets (`x86_64-linux`, `x86_64-macos`) must not change. Auto-detection is unchanged.

### Calling convention (Apple ARM64)

- Integer arguments 1–8 go in `x0`–`x7` (`w<n>` for `int`). Upper bits of `x<n>` for `int` are unspecified; the callee reads only `w<n>`.
- Arguments 9 and later are packed on the stack at their **natural size and alignment** (Apple difference from AAPCS64). An `int` takes 4 bytes at 4-byte alignment; a `long` takes 8 bytes at 8-byte alignment. The first stack argument is at offset 0 from `sp` at the `bl`. Checked against Apple clang.
- Result in `w0` (`int`) or `x0` (`long`).
- `sp` is 16-byte aligned at every `bl`; the stack machine only moves `sp` by multiples of 16.
- The backend uses only caller-saved registers (`x0`–`x2`, `x9`, `x10`) besides `x29`/`x30`, and keeps temporaries on the stack across calls. Nothing else is saved.

### Codegen design highlights

- **Function lookup:** `arm64_find_function(cg, name)` returns the first TU-level `AST_FUNCTION_DECL` with that name (prototype or definition), mirroring `codegen_find_function_decl` in x86. The parser already rejects unknown-name calls and wrong argument counts; the backend does not re-check them.
- **Parameters (callee):** validated as `int`/`long`/`long long`, not unsigned. Slots are assigned before body declarations, in parameter order, in both the pre-scan and the emitter. Parameters are pushed at scope depth 0 after `vec_clear(&cg->locals)`; the body is depth 1, so inner declarations may shadow them. Prologue stores `w<i>`/`x<i>` for `i < 8`; for `i >= 8`, loads from `[x29, #16 + stack_offset]` via `x10` and stores to the slot.
- **Calls (caller):** checks (variadic, return type, parameter types of a prototype). Argument width is the callee's parameter width when a prototype exists and `i` is in range; otherwise the argument's own width. Arguments are evaluated left to right and pushed with `str x0, [sp, #-16]!`.
  - `N <= 8`: pop in reverse into `x<i>`.
  - `N > 8`: lay out stack arguments with Apple packing, `A` = total rounded to 16, `sub sp, sp, #A`, copy each stack argument, load register arguments from `[sp, #A + 16 * (N - 1 - i)]`, `bl _name`, `add sp, sp, #(A + 16 * N)`. If `A + 16 * N > 4095`, reject with `call with more than 4095 bytes of arguments`.
  - The stack invariant `sp == x29 - frame_size` at every statement boundary still holds, because argument temporaries are pushed and popped within one expression.
- **Width helper:** `AST_FUNCTION_CALL` is long iff `arm64_kind_is_long(e->decl_type)`. A `void` call is not long.
- **Statements:** `return;` branches to `L<func>_epilogue`. `AST_TYPEDEF_DECL` as a statement emits nothing. A `void` function that falls off its end gets `mov w0, #0` before the epilogue (harmless). `ret_is_long` is 0 for `void`.
- **Void results:** the parser does not check these; the x86 backend does, in `codegen.c`. The ARM64 backend repeats the same three messages:
  - `error: void function '<func>' cannot return a value`
  - `error: cannot use void function result as return value`
  - `error: cannot use void function result in assignment to '<x>'`
  
  Other uses of a void call's value (for example `f() + 1`) are not checked, as on x86.
- **Linkage:** `static` functions get no `.globl`, as in Stage 182. `inline` and `extern` definitions are emitted like any other.
- **Memory:** `CodeGenArm64.tu` is set by `codegen_arm64_translation_unit`. Nothing new to free.

## 2. Required Tokenizer Changes

None.

## 3. Required Parser Changes

None. `docs/grammar.md` stays as is. The parser already sets `call->decl_type` to the callee's return type and checks argument counts.

## 4. Required AST Changes

None. The backend consumes the existing AST.

## 5. Required Code Generation Changes

- `include/codegen_arm64.h`: `CodeGenArm64` gains `ASTNode *tu`.
- `src/codegen_arm64.c`:
  - `arm64_find_function`.
  - Parameter validation, slots (before body declarations, also in the pre-scan) and prologue stores.
  - Call emission: checks, argument conversion, push and pop into `x0`–`x7`, Apple-packed stack area for more than 8 arguments, `bl _name`, cleanup.
  - Width helper for calls.
  - `return;`, `void` functions, statement-level typedef no-op.
  - Void-result errors (three messages above).
  - Remove the Stage 182 rejections `function parameter`, `function call`, `void return type`, `return without a value` and the statement-level `typedef` rejection.
- `src/version.c`: `VERSION_STAGE "01840000"`.
- No changes to `src/codegen.c`, the x86 peephole pass, or any tokenizer, parser, or AST file.

## 6. Test Plan

### Manifest

- `test/valid/arm64_tiers.txt`: add `# Tier 4 — Phase 4 (stage 184)` with 65 entries, one `4 <path>.c` line each. Directories are not listed.
- Existing 61 (by directory): `bitwise/` 3, `control_flow/` 6, `declarations/` 4, `expressions/` 1, `functions/` 40, `misc/` 1, `stdlib/` 2, `typedefs/` 4. The spec lists them file by file.
- New 4 (in `functions/`): `test_ten_int_args__55`, `test_stack_args_mixed_width__49`, `test_call_int_arg_to_long_param__1`, `test_void_func_early_return__42`.
- Excluded on purpose: the two variadic definitions (Phase 9) and `stdlib/test_time_time__1` (Phase 6).
- No runner changes. `ARM64_TIER` still defaults to `1`.
- Rule for unexpected failures: a tier-4 candidate that fails for a reason outside Phase 4 is removed from the manifest and listed, with its blocker, in the milestone. Scope is not widened to fix it.

### New tests (target-neutral, join tier 4)

Expected values were checked with Apple clang (native arm64) and the current x86_64-macos backend.

- (a) `test/valid/functions/test_ten_int_args__55.c`: `sum10` with ten `int` parameters, two on the stack. Expected 55.
- (b) `test/valid/functions/test_stack_args_mixed_width__49.c`: `mix(int ×8, int i, int j, long k, int l)`. Checks Apple packing: `i` at +0, `j` at +4, `k` at +8, `l` at +16. Expected 49 (1 + 4 + 12 + 32).
- (c) `test/valid/functions/test_call_int_arg_to_long_param__1.c`: `int` argument `-1` to a `long` parameter. Expected 1. Without `sxtw` the test returns 0.
- (d) `test/valid/functions/test_void_func_early_return__42.c`: `void check(int)` with `return;` and falling off the end. Expected 42.

### Verification

1. Native ARM64 (Apple Silicon): `TARGET=arm64-macos ARM64_TIER=4 ./test/valid/run_tests.sh` reports 504 of 1301 in scope and 504/504 passing. `ARM64_TIER=3` gives 439/439, `ARM64_TIER=2` gives 73/73, `ARM64_TIER=1` gives 5/5.
2. `test_arm64_skeleton_asm` still passes. Its "not yet supported" probe is a `double` local (Phase 8), which this stage does not touch.
3. macOS default target: full portable suite passes at 2178.
4. Linux regression: generated `.asm` for every test source under `x86_64-linux` is byte-identical to stage 183.
5. macOS self-host: `./build.sh --mode=self-host` passes C0→C1→C2, including the expanded `src/codegen_arm64.c`.
6. Linux self-host: remains pending. Record the status in the milestone.

If any manifest entry is removed under the unexpected-failure rule, the counts above drop accordingly; record the change in the milestone.

## Findings and Decisions

Decisions made before implementation:

1. **Tier-4 list is from AST analysis.** Every `test/valid` program not already in the manifest was classified by the earliest roadmap phase covering it, using `--print-ast` output. 64 programs need Phase 4 and nothing later; 3 are left out on purpose (see Test Plan). Result: 61 existing plus 4 new.
2. **Undeclared callees are not Phase 4.** Names with no declaration become `AST_INDIRECT_CALL`, which stays rejected until Phase 6.
3. **Void-result checks live in the codegen, not the parser.** The ARM64 backend repeats the three x86 messages in the same places.
4. **Known gap (not fixed this stage).** Unnamed prototype parameters (for example `int f(unsigned);`) do not set `is_unsigned` in the parser, so the backend cannot reject them. This is the same class as the open item "unsigned return types not recorded". No tier-4 test hits it, and this stage makes no parser change.
5. **Stack packing follows Apple clang.** Natural-size packing is verified by the two stack-argument tests (a) and (b).
6. **No backend re-check of argument counts.** The parser already rejects wrong argument counts.
7. **Call-site stack limit.** Argument areas over 4095 bytes are rejected, matching the immediate-range limit used for frames.

## Implementation Plan

Order:

1. Tokenizer: none.
2. Parser: none.
3. AST: none.
4. Codegen: `include/codegen_arm64.h`, then `src/codegen_arm64.c`.
5. Tests: four new valid tests in `test/valid/functions/`, `test/valid/arm64_tiers.txt` tier-4 section.
6. `src/version.c`: `VERSION_STAGE "01840000"`.
7. Verification: ARM64 tiers 1–4, full default suite, Linux `.asm` byte-identity against stage 183.
8. Commit (only when the user asks).
9. Self-host: macOS C0→C1→C2; record Linux self-host as pending.
10. Docs: README, checklist, milestone, transcript, self-compilation report, roadmap (`docs/outlines/arm64-macos-backend-roadmap.md`: Phase 4 "Stage 184 scope" paragraph, indirect calls moved to Phase 6, tier-4 row becomes "Phase-4 files from all of `test/valid` (65 entries; see Stage 184 spec)").

Pause after each step for review.

## Notes

- Out of scope: everything in "Still rejected", indirect calls and function pointers (Phase 6), variadic calls including Apple's all-variadic-on-stack rule (Phase 9), narrow argument extension at call sites (Phase 7), register allocation and other optimization (ARM64 `-O2` stays a no-op), and the x86 defect 2 fixes (separate stage).
- `functions/` still has 55 programs outside the manifest after this stage: Phase 5 (18), Phase 6 (24), Phase 7 (9), Phase 8 (2), Phase 9 (2).
- This kickoff is planning only. It makes no compiler source, test, runner, or manifest changes.
