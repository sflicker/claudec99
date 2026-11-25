# Stage 185 Kickoff: ARM64 Globals and Static Locals (Phase 5)

## Derived Values

| Item | Value |
|------|-------|
| STAGE_LABEL | stage-185 |
| STAGE_DISPLAY | Stage 185 |
| Spec | `docs/stages/ClaudeC99-spec-stage-185-arm64-globals-static-locals.md` |
| Backend changed | `include/codegen_arm64.h` (`Arm64Local` gains `symbol` and `via_got`; new `Arm64Static`; `CodeGenArm64` gains `globals` and `statics`), `src/codegen_arm64.c` |
| Manifest | `test/valid/arm64_tiers.txt`: new `# Tier 5 — Phase 5 (stage 185)` section, 60 `5 <path>.c` lines |
| Manifest split | 52 Phase-5 files, 4 missed Phase-4 files (`functions/`), 4 new tests |
| New tests | `test/valid/declarations/test_global_long_compound_assign__1.c`, `test/valid/declarations/test_static_local_long_const_init__1.c`, `test/valid/declarations/test_extern_libc_global__1.c`, `test/valid/functions/test_param_shadows_global__8.c` |
| Left out on purpose | String literals (moved to Phase 6); `test_pp_predef_x86_64_ifdef` and `test_target_platform_macros` (x86-only macro tests, never ARM64 entries) |
| VERSION_STAGE | `01850000` (stage 184 set `01840000`) |
| Expected output | Native `TARGET=arm64-macos ARM64_TIER=5 ./test/valid/run_tests.sh`: 564 of 1305 in scope, 564/564 passing (504 through tier 4 + 60 tier 5); `ARM64_TIER=4` still 504/504, `ARM64_TIER=3` 439/439, `ARM64_TIER=2` 73/73, `ARM64_TIER=1` 5/5; `test_arm64_skeleton_asm` still passes; Linux `.asm` byte-identical to stage 184 apart from `__TIME__`; x86 output unchanged; default macOS suite 2182 (2178 + 4 new valid); macOS self-host C0→C1→C2 passes; Linux self-host recorded as pending |

## 1. Spec Summary

Stage 185 is Phase 5 of the `arm64-macos` roadmap. It extends the backend from programs whose only storage is the stack frame (Stage 184) to programs with static storage. Stage 184 remains the baseline for everything not listed here.

Supported in this stage (in addition to Stage 184):

- **File-scope objects:** `int`/`long`/`long long` (`const` allowed), with or without an initializer; `static`; `extern` declarations; tentative definitions and repeated declarations of one object; declaration lists (`int a = 1, b, c = 3;`).
- **Block-scope statics:** `static` `int`/`long`/`long long` in any block, with or without an initializer. The value persists across calls. Each declaration is a separate object, even with the same name in another block or function.
- **Static initializers:** file scope uses the `AST_INT_LITERAL` the parser already folds. Block scope accepts integer literals, `+ - * / % << >> & ^ | < <= > >= == != && ||`, unary `- ~ ! +` and `?:` over them, evaluated at compile time.
- **Uses:** read, assignment, compound assignment, prefix/postfix `++`/`--`, call arguments, conditions, shadowing by locals and parameters.
- **Externals:** an `extern` object with no definition in the translation unit is reached through the GOT (e.g. libc `optind`).

Still rejected with `error: arm64-macos: <construct> not yet supported`:

- **Phase 6:** string literals; pointers, arrays, structs, unions, `&`, `*`, `sizeof`, initializer lists, compound literals, indirect calls, function designators used as values. A file-scope object of such a type gets `<kind> type`. `sizeof` in a block-scope static initializer gets `sizeof`.
- **Phase 7:** `char`/`short`/`unsigned` objects (file or block scope) and character literals, including in static initializers.
- **Phase 8:** floating point. **Phase 9:** varargs.

Removed: the Stage 182 messages `global variable` and `static local variable`. The `extern declaration` check in `arm64_declaration` stays; the parser makes it unreachable. Block-scope `extern` declarations need no backend work (the parser rejects them).

### Mach-O data model

| Object | Symbol | Linkage |
|--------|--------|---------|
| File-scope `x` | `_x` | `.globl _x`, unless `static` |
| Block-scope `static` `x` in `f` | `_f.x.<n>`, `<n>` from TU-wide `label_count` | local |

Data is emitted after the last function, in this order: initialized file-scope definitions, initialized block-scope statics, then zero-fill objects (uninitialized definitions and statics, same two orders). Initialized data goes in `__DATA,__data` (`.p2align 2`, `.long`; or `.p2align 3`, `.quad` for `long`). Zero-fill uses `.zerofill __DATA,__bss,<sym>,<size>,<log2 align>`, not `.comm`. An `extern`-only object emits nothing.

Access sequences:

- Defined object: `adrp x9, _g@PAGE` then `ldr`/`str w0|x0, [x9, _g@PAGEOFF]`.
- `extern`-only object: `adrp x9, _g@GOTPAGE`, `ldr x9, [x9, _g@GOTPAGEOFF]`, then `ldr`/`str [x9]`.

Every access emits its whole sequence; nothing is cached in `x9`.

## 2. Required Tokenizer Changes

None.

## 3. Required Parser Changes

None. `docs/grammar.md` stays as is.

## 4. Required AST Changes

None. The backend consumes the existing AST.

## 5. Required Code Generation Changes

### `include/codegen_arm64.h`

- `Arm64Local` gains `const char *symbol` (`NULL` for a frame slot, otherwise `_x` or `_f.x.<n>`) and `int via_got`.
- New `Arm64Static`: `symbol`, `is_long`, `is_initialized`, `value`.
- `CodeGenArm64` gains `Vec globals` and `Vec statics`.

### `src/codegen_arm64.c`

- **Lookup:** `arm64_find_local` stays innermost-first. New `arm64_find_var` falls back to `globals`. `arm64_require_local` becomes `arm64_require_var`; an unknown name is rejected with `function designator`.
- **Access:** `arm64_var_access(cg, op, reg, var)` emits a frame-slot access through `arm64_slot_access`, or one of the two `x9` sequences above. It replaces `arm64_slot_access` on variable-reference, assignment, `++`/`--` and declaration-initializer paths. Prologue parameter stores stay on `arm64_slot_access`. `arm64_expr_is_long` uses `arm64_find_var`.
- **File-scope pre-pass** (in `codegen_arm64_translation_unit`, before any function): for each `AST_DECLARATION`, including children of a file-scope `AST_DECL_LIST`:
  1. Reject non-`int`/`long`/`long long` or unsigned types with `<kind> type`.
  2. Find or create the `globals` entry. The first declaration fixes `is_long`.
  3. A declaration is a definition if `storage_class != SC_EXTERN` or it has an initializer. The initializer must be `AST_INT_LITERAL`; any other node is rejected with its construct name. `static` on any declaration gives internal linkage.
  4. After the pass: an entry with no definition gets `via_got = 1`; entries with a definition are emitted as data.
  - The per-node loop skips `AST_DECLARATION` and `AST_DECL_LIST`. `AST_TYPEDEF_DECL` is still skipped.
- **Block-scope statics** (`arm64_declaration`):
  - No frame slot: `arm64_prescan` skips static declarations, so pre-scan and emitter agree.
  - Symbol `_<func>.<name>.<n>`, `<n>` from `cg->label_count++`.
  - Initializer via `arm64_eval_const_init`, mirroring x86 `eval_const_init` in `codegen.c`, computing in `long`. Rejects `sizeof` (with `sizeof`) and character literals (with `character literal`); unsigned literals rejected with `unsigned integer literal`. Missing initializer means zero-fill.
  - Pushed onto `locals` at the current depth with its `symbol`, and recorded in `statics`. No code emitted at the declaration.
  - Errors (same as x86): `error: initializer for block-scope static '<x>' must be a constant expression`; `error: division by zero in initializer for static '<x>'`.
- **Unchanged:** function symbols and calls as in Stage 184. x86 backends untouched.
- **Memory:** `Vec globals` and `Vec statics` freed with the backend state.

### `src/version.c`

- `VERSION_STAGE "01850000"`.

## 6. Test Plan

### Manifest

- `test/valid/arm64_tiers.txt`: add `# Tier 5 — Phase 5 (stage 185)` with 60 `5 <path>.c` lines. Directories are not listed.
- Tier 5 breakdown:

| Directory | Phase 5 | Missed Phase 4 | New |
|-----------|---------|----------------|-----|
| declarations | 47 | — | 3 |
| functions | 4 | 4 | 1 |
| typedefs | 1 | — | — |
| **Total** | **52** | **4** | **4** |

- Phase-5 list (file by file) and missed-Phase-4 list are in the spec under "Tier 5 set". Missed Phase 4: `functions/test_block_scope_fn_decl__0`, `functions/test_callee_saved_r12_r15__0`, `functions/test_static_func__13`, `functions/test_static_inline__0`.
- No runner changes. `ARM64_TIER` still defaults to `1`.
- Rule for unexpected failures: a tier-5 candidate that fails for a reason outside Phase 5 is removed from the manifest and listed, with its blocker, in the milestone. Scope is not widened to fix it.

### New tests (target-neutral, join tier 5)

Expected values were checked with Apple clang and the current x86_64-macos backend.

1. `declarations/test_global_long_compound_assign__1.c`: 64-bit global loads and stores, plus `++`/`--`/`+=` on an `int` global. Avoids `++`/`--` on `long`, because of the x86 defect below.
2. `declarations/test_static_local_long_const_init__1.c`: `long` block-scope static with a constant initializer `(1L << 40) + 2 * 3`, persisting across calls.
3. `declarations/test_extern_libc_global__1.c`: `extern int optind;` returns its initial value 1 (GOT path).
4. `functions/test_param_shadows_global__8.c`: parameter `x` shadows global `x`. `f(3) + x` returns 8.

### Verification

1. Native ARM64: `TARGET=arm64-macos ARM64_TIER=5 ./test/valid/run_tests.sh` reports 564 of 1305 in scope and 564/564 passing. Tiers 1–4 keep their counts.
2. `test_arm64_skeleton_asm` still passes (its probe is a `double` local, Phase 8).
3. macOS default target: full portable suite passes at 2182.
4. Linux regression: generated `.asm` for every test source under `x86_64-linux` is byte-identical to stage 184 apart from `__TIME__`. Compare Stage 184 C2 against Stage 185 C2 (or two clang-built compilers).
5. macOS self-host: `./build.sh --mode=self-host` passes C0→C1→C2, including the expanded `src/codegen_arm64.c`.
6. Linux self-host: remains pending. Record the status in the milestone.

If any manifest entry is removed under the unexpected-failure rule, counts drop accordingly; record the change in the milestone.

## Planned Documentation

- Milestone, transcript, README, checklist, self-compilation report.
- Roadmap (`docs/outlines/arm64-macos-backend-roadmap.md`): Phase 5 retitled "Global Variables and Static Locals" with a "Stage 185 scope" paragraph and corrected data-layout table; string literals moved to Phase 6; tier-5 row becomes "Phase-5 files from all of `test/valid` (60 entries; see Stage 185 spec)"; x86 `long` `++`/`--` defect added to open items.

## Implementation Plan

Order:

1. Tokenizer: none.
2. Parser: none.
3. AST: none.
4. Codegen: `include/codegen_arm64.h`, then `src/codegen_arm64.c`.
5. Tests: four new valid tests; `test/valid/arm64_tiers.txt` tier-5 section.
6. `src/version.c`: `VERSION_STAGE "01850000"`.
7. Verification: ARM64 tiers 1–5, default suite, Linux `.asm` byte-identity.
8. Self-host: macOS C0→C1→C2; record Linux self-host as pending.
9. Docs: milestone, transcript, README, checklist, self-compilation report, roadmap.
10. Commit (only when the user asks).

## Findings and Decisions

1. **No blocking ambiguities.**
2. **String literals deferred to Phase 6.** No test uses a string literal without also needing pointers or `char`.
3. **Missed Phase-4 tests join tier 5, not tier 4.** This keeps the recorded tier-4 counts (504) unchanged.
4. **Linux `.asm` identity** is checked with same-kind compilers (Stage 184 C2 vs Stage 185 C2).
5. **Unverified on Linux from this host:** `test_extern_libc_global__1` (`optind`). Linux links with `-no-pie`; a copy relocation is expected to work.
6. **Pre-existing x86 defect (out of scope):** `++`/`--` on `long` computes in 32 bits on x86 (e.g. `long v = 5000000000L; v++;`). ARM64 is correct. New tests avoid it. Follow-up belongs in a `docs/defects/` entry for a later x86 stage.

## Notes

- Out of scope: everything in "Still rejected"; address constants in initializers (`int *p = &x;`) and aggregate globals (Phase 6); TLS, `__attribute__`, section placement; read-only placement of `const` objects (they go in `__DATA,__data`); x86 defect fixes.
- After this stage, 741 `test/valid` programs remain outside the manifest (Phase 6: 347, Phase 7: 263, Phase 8: 96, Phase 9: 33, x86-only: 2).
- This kickoff is planning only. It makes no compiler source, test, runner, or manifest changes.
