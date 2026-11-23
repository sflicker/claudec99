# stage-184 Transcript: ARM64 Functions and Calls (Phase 4)

## Summary

Stage 184 extends the native `arm64-macos` backend from single-function code with control flow to multi-function programs. Functions may take `int`, `long`, and `long long` parameters (non-unsigned), including parameters beyond the eighth. Parameters beyond the eighth are read from the caller's stack area using Apple's natural-size packing: an `int` takes 4 bytes at 4-byte alignment and a `long` takes 8 bytes at 8-byte alignment. Direct calls by name are supported to functions defined in the translation unit and to external functions such as `labs` and `exit`. When the callee has a prototype, each argument is converted to the parameter type. Without a prototype, the argument keeps its own width after default promotions. Call results have the callee's return width. `void` functions are supported, including `return;` and falling off the end. Block-scope function declarations emit nothing.

Calls to variadic functions, non-integer parameter and return types, and void results used as values are rejected. A `void` call used as a value is rejected with the same messages as x86: `void function '<f>' cannot return a value`, `cannot use void function result as return value`, and `cannot use void function result in assignment to '<x>'`. Stage 182 rejections for `function parameter`, `function call`, `void return type`, and `return without a value` are removed. Still rejected with `arm64-macos: <construct> not yet supported` are variadic calls, pointer and aggregate parameters, indirect calls, globals, unsigned and narrow types, floating point, and varargs.

No tokenizer, parser, AST, or grammar changes were made. The x86 targets are unchanged. Calls keep their temporaries on the stack, so the backend uses only caller-saved registers and needs no callee-saved spills. The stack pointer is still `x29 - frame_size` at every statement boundary.

## Plan

The kickoff (`docs/kickoffs/stage-184-kickoff.md`) records the derived stage values and planned changes. The spec's tier-4 set of 65 entries (61 existing, 4 new) and its three excluded files (two variadic definitions and `stdlib/test_time_time__1`) were used as written.

## Changes Made

### Step 1: Codegen Header

- `include/codegen_arm64.h`: `CodeGenArm64` gains `ASTNode *tu`, set by `codegen_arm64_translation_unit` and used for function lookup.

### Step 2: Codegen Source

- `src/codegen_arm64.c`: `arm64_find_function` returns the first translation-unit-level `AST_FUNCTION_DECL` with the given name, mirroring `codegen_find_function_decl` in the x86 backend.
- `src/codegen_arm64.c`: `arm64_stack_arg_offset` computes Apple natural-size offsets for arguments 9 and later. The callee and the caller share it.
- `src/codegen_arm64.c`: `arm64_check_param` rejects parameters that are not `int`/`long`/`long long` or are unsigned, with `<kind> parameter type`.
- `src/codegen_arm64.c`: parameter frame slots are allocated before body declarations, and the pre-scan does the same. Parameters are pushed as scope-depth-0 locals after `vec_clear(&cg->locals)`.
- `src/codegen_arm64.c`: the prologue stores `w<i>`/`x<i>` for parameters 0 to 7. For parameter 8 and later it loads `w10`/`x10` from `[x29, #16 + stack_off]` and stores it to the slot.
- `src/codegen_arm64.c`: `arm64_call` checks for variadic callees (`call to variadic function`), non-integer call return types (`<kind> return type`), and non-integer prototype parameters (`<kind> parameter type`).
- `src/codegen_arm64.c`: `arm64_call` evaluates arguments left to right at the prototype parameter width, or at their own width without a prototype. Each argument is pushed with `str x0, [sp, #-16]!`.
- `src/codegen_arm64.c`: for N <= 8, arguments are popped into `x(N-1)` through `x0`. For N > 8, the stack area is reserved with `sub sp, sp, #A`, stack arguments are copied at their packed offsets, `x0`–`x7` are loaded, `bl _<name>` is emitted, and `add sp, sp, #(A + 16N)` restores the stack. A total above 4095 bytes is rejected with `call with more than 4095 bytes of arguments`.
- `src/codegen_arm64.c`: helpers `arm64_param_at` and `arm64_arg_is_long` were added.
- `src/codegen_arm64.c`: `arm64_expr_is_long` treats an `AST_FUNCTION_CALL` as long when its `decl_type` is `long` or `long long`.
- `src/codegen_arm64.c`: `return;` branches to `L<func>_epilogue`. `void` return types are accepted, and `ret_is_long` is 0 for them.
- `src/codegen_arm64.c`: an `AST_TYPEDEF_DECL` statement emits nothing.
- `src/codegen_arm64.c`: void-result checks in `return` and assignment report the same messages as x86.
- `src/codegen_arm64.c`: removed the Stage 182 rejections for `function parameter`, `function call`, `void return type`, and `return without a value`.

### Step 3: Version

- `src/version.c`: `VERSION_STAGE` set to `01840000`.

### Step 4: Manifest

- `test/valid/arm64_tiers.txt`: new `# Tier 4 — Phase 4 (stage 184)` section with 65 `4 <path>.c` entries (61 existing, 4 new). No manifest entries were removed. No runner changes; `ARM64_TIER` still defaults to `1`.

### Step 5: Tests

- New `test/valid/functions/test_ten_int_args__55.c`: ten `int` arguments, with the last two on the stack (expected 55).
- New `test/valid/functions/test_stack_args_mixed_width__49.c`: stack arguments of mixed width, with `int` at +0 and +4, `long` at +8, and `int` at +16 (expected 49).
- New `test/valid/functions/test_call_int_arg_to_long_param__1.c`: an `int` argument of -1 passed to a `long` parameter is sign-extended (expected 1).
- New `test/valid/functions/test_void_func_early_return__42.c`: a `void` function with `return;` and falling off the end (expected 42).

### Step 6: Docs and Checkpoints

- Added the Stage 184 section to `docs/outlines/checklist.md`. No existing TODO item was specific to ARM64 functions, so none was flipped.
- Added the Through Stage 184 entry, updated arm64 backend bullet, and updated test totals to `README.md`.
- Added the kickoff, milestone, and transcript artifacts. Updated `docs/self-compilation-report.md` with the stage 184 entry.
- Self-host checkpoints recorded for C0 and C1 (`dbd94bd`, `1fa55f2`). Roadmap Phase 4 result committed (`5ddb961`).

## Final Results

- **Build**: Successful. `VERSION_STAGE` is `01840000`. C0 `00.03.01840000.01340` (AppleClang_21_0_0_21000101), C1 `00.03.01840000.01341`, C2 `00.03.01840000.01342`.
- **Native ARM64 tier 4 (`TARGET=arm64-macos ARM64_TIER=4`)**: 504 of 1301 tests in scope, 504/504 pass, under both the clang-built compiler and self-hosted C2.
- **Native ARM64 tier 3**: 439/439 pass. **Tier 2**: 73/73 pass. **Tier 1**: 5/5 pass.
- **Portable (macOS, x86_64-macos under Rosetta 2, `test/run_all_tests.sh`)**: 2178 passed, 0 failed (249 unit, 1301 valid, 261 invalid, 196 integration, 50 print-AST, 100 print-tokens, 21 print-asm). Includes `test_arm64_skeleton_asm`, which still passes with its `double` probe. Up from 2174 at stage 183.
- **Self-host (macOS, `./build.sh --mode=self-host`)**: C0, C1, and C2 each pass 2178 tests.
- **Regression**: Linux-target `.asm` for all test sources is byte-identical to the Stage 183 baseline when generated by the Stage 184 C2, except `test_predefined_macro_time__0` (`__TIME__`). Error-path messages were spot-checked.
- **Not run**: Linux x86-64 self-host (pending).

## Session Flow

1. Read the stage-184 spec, the stage-183 milestone and transcript, and the artifact templates.
2. Wrote the kickoff and reviewed the relevant codegen paths.
3. Implemented the `CodeGenArm64` header field and the codegen source (function lookup, parameters, calls, returns, void results).
4. Added the tier-4 manifest section, the four new functions tests, and `VERSION_STAGE`.
5. Built and ran native ARM64 tiers 1 through 4, then the macOS portable suite. All native tiers passed.
6. Ran the macOS ARM64 self-host cycle (C0, C1, C2), each at 2178/2178, and checked Linux `.asm` byte-identity.
7. Wrote the milestone, transcript, checklist, README, and self-compilation report artifacts.

## Notes

- Apple stack packing was verified against Apple clang for `(int, int, long, int)` stack arguments at offsets +0, +4, +8, and +16.
- The conditional and call width rules follow the spec. Without a prototype, an argument keeps its own width.
- No tier-4 manifest entries were removed under the unexpected-failure rule.
- Pre-existing observation: an AppleClang-built compiler emits `mov eax, -1` for `test_enum_const_expr_complement__0`, while a self-hosted compiler emits `mov eax, 4294967295`. Byte-identity comparisons must use compilers built the same way.
- Follow-ups: Linux x86-64 self-host verification; Phase 5 (globals and static/extern locals); Phase 6 (pointers, aggregates, indirect calls); Phase 7 (unsigned and narrow types, narrow argument extension); Phase 8 (floating point); Phase 9 (variadic calls).

## Commit

- Implementation: `02d0c4c` (stage 184: ARM64 functions and calls, Phase 4).
- Spec: `f22fd46` (docs: stage 184 spec).
- Self-host checkpoints: `dbd94bd` (C0), `1fa55f2` (C1).
- Self-host report: `917913c` (docs: stage 184 self-compilation report).
