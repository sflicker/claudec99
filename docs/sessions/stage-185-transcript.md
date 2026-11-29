# stage-185 Transcript: ARM64 Globals and Static Locals (Phase 5)

## Summary

Stage 185 extends the native `arm64-macos` backend from stack-only storage to static storage. File-scope `int`, `long`, and `long long` objects are supported, whether defined, initialized, tentative, `static`, or `extern`. Block-scope `static` locals are supported with constant-expression initializers evaluated at compile time, and each such object keeps its value across calls. Reads, assignments, compound assignment, and prefix and postfix `++`/`--` work on all of these objects. A parameter or local shadows a global of the same name. An `extern` object with no definition in the translation unit (such as libc's `optind`) is reached through the GOT.

Defined objects are emitted into `__DATA,__data` (initialized) or through `.zerofill __DATA,__bss` (uninitialized), and are addressed page-relative through `x9`. Block-scope statics use local symbols of the form `_<func>.<name>.<n>`. Initializers are truncated to 32 bits for `int`. Compile-time errors for a non-constant static initializer and for division by zero in a static initializer match the x86 messages.

The stage is limited to `int`, `long`, and `long long` objects. String literals moved to Phase 6 because no tier-5 test needs them without also needing pointers or `char`. Pointers, arrays, structs, unsigned and narrow types, floating point, and variadic calls remain rejected. The x86 backends are unchanged. An existing x86 defect, where `++`/`--` on a `long` computes in 32 bits, was found during test design and is recorded as an open item, not fixed in this stage.

## Plan

The kickoff (`docs/kickoffs/stage-185-kickoff.md`) records the derived stage values and planned changes. The spec's tier-5 set of 60 entries (52 Phase-5 programs, 4 missed Phase-4 programs, 4 new tests) was used as written. The planned `long` `++`/`--` test was replaced by `test_global_long_compound_assign__1`, which avoids the x86 defect.

## Changes Made

### Step 1: Codegen Header

- `include/codegen_arm64.h`: `Arm64Local` gains `const char *symbol` (`NULL` for a frame slot) and `int via_got`.
- `include/codegen_arm64.h`: new `Arm64Static` struct with `symbol`, `is_long`, `is_global`, `is_initialized`, and `value`.
- `include/codegen_arm64.h`: `CodeGenArm64` gains `Vec globals` (one `Arm64Local` per file-scope name) and `Vec statics`.

### Step 2: Codegen Source

- `src/codegen_arm64.c`: `arm64_find_var` searches locals innermost first, then globals. `arm64_require_local` is replaced by `arm64_require_var`.
- `src/codegen_arm64.c`: `arm64_var_access` emits the load or store for frame slots (through `arm64_slot_access`), for defined objects (`adrp x9, _x@PAGE` with `ldr`/`str [x9, _x@PAGEOFF]`), and for extern-only objects (`adrp x9, _x@GOTPAGE`, `ldr x9, [x9, _x@GOTPAGEOFF]`, then load or store through `x9`).
- `src/codegen_arm64.c`: variable reads, assignments, compound assignment, `++`/`--`, and declaration initializers use `arm64_var_access`. Parameter stores in the prologue still use `arm64_slot_access`.
- `src/codegen_arm64.c`: `arm64_expr_is_long` uses `arm64_find_var` for variable references and assignments.
- `src/codegen_arm64.c`: `codegen_arm64_translation_unit` runs a pre-pass over every file-scope `AST_DECLARATION`, including children of `AST_DECL_LIST`. It rejects unsupported types with `<kind> type`, creates or finds the `globals` entry, merges declarations (definition if non-extern or initialized; `static` on any declaration suppresses `.globl`), requires integer-literal initializers, and marks entries with no definition as `via_got`. The per-node loop skips `AST_DECLARATION` and `AST_DECL_LIST`.
- `src/codegen_arm64.c`: file-scope data is emitted after the last function, in this order: initialized definitions, initialized block-scope statics, then zero-fill objects in the same two orders. `.globl` is emitted only for non-static definitions.
- `src/codegen_arm64.c`: `arm64_declaration` handles block-scope `static` declarations with no frame slot, symbol `_<func>.<name>.<n>` (`n` from `label_count`), a `statics` record, and no emitted code. `arm64_prescan` skips static declarations.
- `src/codegen_arm64.c`: `arm64_eval_const_init` mirrors `eval_const_init` in `src/codegen.c` and computes in `long`. It rejects `sizeof` (`sizeof`, Phase 6) and character literals (`character literal`, Phase 7). Unsigned integer literals are rejected with `unsigned integer literal`.
- `src/codegen_arm64.c`: new errors `initializer for block-scope static '<x>' must be a constant expression` and `division by zero in initializer for static '<x>'`.
- `src/codegen_arm64.c`: removed the Stage 182 rejections for `global variable` and `static local variable`. The `extern declaration` check in `arm64_declaration` is kept.

### Step 3: Version

- `src/version.c`: `VERSION_STAGE` set to `01850000`.

### Step 4: Manifest

- `test/valid/arm64_tiers.txt`: new `# Tier 5 — Phase 5 (stage 185)` section with 60 `5 <path>.c` entries. No entries were removed. No runner changes; `ARM64_TIER` still defaults to `1`.

### Step 5: Tests

- New `test/valid/declarations/test_global_long_compound_assign__1.c`: 64-bit global loads and stores, plus `+=`, `--`, and `++` on an `int` global (no `++`/`--` on the `long`).
- New `test/valid/declarations/test_static_local_long_const_init__1.c`: a block-scope `long` static with initializer `(1L << 40) + 2 * 3`, persisting across two calls.
- New `test/valid/declarations/test_extern_libc_global__1.c`: `extern int optind;` returned from `main` (expected 1), exercising the GOT path.
- New `test/valid/functions/test_param_shadows_global__8.c`: parameter `x` shadows global `x` (expected 8).

### Step 6: Docs and Checkpoints

- Added the Stage 185 section to `docs/outlines/checklist.md`. No existing TODO item was specific to ARM64 globals, so none was flipped.
- Added the Through Stage 185 entry and updated the portable test totals in `README.md`.
- Added the milestone and transcript artifacts. Updated `docs/self-compilation-report.md` with the stage 185 entry.
- Self-host bootstrap fix committed separately as `7403a55`: a cast to a typedef-name pointer-to-pointer was replaced with an implicit `void *` conversion.

## Final Results

- **Build**: Successful. `VERSION_STAGE` is `01850000`. C0 `00.03.01850000.01349` (AppleClang), C1 `00.03.01850000.01350`, C2 `00.03.01850000.01351`.
- **Native ARM64 tier 5 (`TARGET=arm64-macos ARM64_TIER=5`)**: 564 of 1305 tests in scope, 564/564 pass. Tests were repeated under the self-hosted C2 with the same results.
- **Native ARM64 tier 4**: 504/504 pass. **Tier 3**: 439/439. **Tier 2**: 73/73. **Tier 1**: 5/5.
- **Portable (macOS, `test/run_all_tests.sh`)**: 2182 passed, 0 failed (249 unit, 1305 valid, 261 invalid, 196 integration, 50 print-AST, 100 print-tokens, 21 print-asm). Up from 2178 at stage 184.
- **Self-host (macOS, `./build.sh --mode=self-host`)**: C0, C1, and C2 each pass 2182 tests.
- **Regression**: Linux-target `.asm` from the Stage 185 C2 is byte-identical to the Stage 184 baseline except the `__DATE__`/`__TIME__` strings and the 4 new tests.
- **Not run**: Linux x86-64 self-host (pending).

## Session Flow

1. Read the stage-185 spec, the stage-184 milestone and transcript, and the artifact templates.
2. Wrote the kickoff and reviewed the static-storage paths in the x86 backend and the Mach-O data model.
3. Implemented the header structures, file-scope pre-pass, and access helpers in the ARM64 codegen.
4. Implemented block-scope statics and constant-initializer evaluation, then added the tier-5 manifest section, the four new tests, and `VERSION_STAGE`.
5. Built and ran native ARM64 tiers 1 through 5 and the macOS portable suite. All native tiers passed.
6. Ran the macOS ARM64 self-host cycle. C0→C1 failed on a parser limitation (cast to typedef-name pointer-to-pointer). The source was adjusted in `7403a55`, and the second run passed through C2.
7. Wrote the milestone, transcript, checklist, README, and self-compilation report artifacts, and checked Linux `.asm` byte-identity.

## Notes

- The parser limitation is open: `*(ASTNode **)vec_get(...)` fails with `error: expected expression, got ')'`. The workaround in `src/codegen_arm64.c` uses an implicit `void *` conversion instead.
- The x86 defect is open: `++`/`--` on a `long` computes in 32 bits. Counterexample: `long v = 5000000000L; v++;` does not yield `5000000001L` on x86_64-macos. The ARM64 backend computes it correctly. The planned test that used `++` on a `long` was replaced by `test_global_long_compound_assign__1`.
- Phase 6 (string literals, pointers, arrays, structs, indirect calls); Phase 7 (unsigned and narrow types, `char`); Phase 8 (floating point); Phase 9 (variadic calls) remain as follow-ups.
- Byte-identity comparisons must use compilers built the same way, as noted in the Stage 184 report.

## Commit

- Implementation: `b511092` (stage 185: ARM64 globals and static locals, Phase 5).
- Self-host fix: `7403a55` (stage 185: avoid typedef double-pointer cast for self-host).
- Self-host report: `85c54ce` (docs: stage 185 self-compilation report).
