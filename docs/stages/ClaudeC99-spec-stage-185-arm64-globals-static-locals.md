# ClaudeC99 Stage 185 — ARM64 Globals and Static Locals (Phase 5)

## Goal

Extend the `arm64-macos` backend (`src/codegen_arm64.c`) from programs whose
only storage is the stack frame (Stage 184) to programs with static storage:

- file-scope `int`/`long`/`long long` objects: defined, initialized,
  tentative, `static` and `extern`
- block-scope `static` objects, with constant-expression initializers
- reads, writes, compound assignment and `++`/`--` on all of them
- references to an `extern` object defined outside the translation unit, through
  the GOT

This unlocks **ARM64 tier 5**, which has 60 new manifest entries:

- 52 existing tests whose only remaining blocker is Phase 5.
- 4 existing Phase-4 tests that the Stage 184 analysis missed.
- 4 new tests.

Every entry is listed file by file under "Tier 5 set". The x86 targets
(`x86_64-linux`, `x86_64-macos`) must not change.

**String literals move to Phase 6.** The roadmap put them in Phase 5, but a
string literal is a `char` array that decays to a pointer. AST analysis found
**no** test that uses a string literal without also needing pointers (Phase 6) or
`char` (Phase 7). Emitting them now would unlock nothing and could not be tested.
See "Roadmap changes".

---

## Scope

### Supported in this stage (in addition to Stage 184)

| Category | Supported |
|----------|-----------|
| File-scope objects | `int`, `long`, `long long` (`const` allowed), with or without an initializer; `static` (internal linkage); `extern` declarations; tentative definitions and repeated declarations of one object; declaration lists (`int a = 1, b, c = 3;`) |
| Block-scope statics | `static int`/`long`/`long long` in any block, with or without an initializer; the value persists across calls; each declaration is a separate object, even with the same name in another block or function |
| Static initializers | File scope: the parser already folds them to an `AST_INT_LITERAL`. Block scope: integer literals and `+ - * / % << >> & ^ \| < <= > >= == != && \|\|`, unary `- ~ ! +` and `?:` over them, evaluated at compile time |
| Uses | Every use a local already supports: read, assignment, compound assignment (lowered by the parser), prefix/postfix `++`/`--`, as call arguments, in conditions; shadowing by locals and parameters |
| Externals | An `extern` object with no definition in the translation unit is reached through the GOT (e.g. libc's `optind`) |

### Still rejected (`arm64-macos: <construct> not yet supported`)

- **Phase 6:** string literals; pointers, arrays, structs, unions, `&`, `*`,
  `sizeof`, initializer lists, compound literals, indirect calls, function
  designators used as values.
  - A file-scope object of one of these types is rejected with the same
    `<kind> type` message as a local of that type, e.g. `pointer type`.
  - `sizeof` in a block-scope static initializer is rejected with `sizeof`.
- **Phase 7:** `char`/`short`/`unsigned` objects (file scope or block scope)
  and character literals, including in a static initializer.
- **Phase 8:** floating point. **Phase 9:** varargs.

Block-scope `extern` object declarations need no backend work: the parser
already rejects them (`storage class specifier not allowed in block scope`).

The Stage 182 messages `global variable` and `static local variable` are
**removed**, because these constructs are now supported. The `extern declaration`
check in `arm64_declaration` stays; the parser makes it unreachable.

---

## Mach-O data model

All of this was checked by assembling and linking with `clang -arch arm64` and
running the result. `nm` showed the expected symbol kinds: `D`/`d` for data and
`B`/`b` for zero-fill, upper case meaning global.

### Symbols

| Object | Symbol | Linkage |
|--------|--------|---------|
| File-scope `x` | `_x` | `.globl _x`, unless `static` |
| Block-scope `static` `x` in function `f` | `_f.x.<n>`, where `<n>` comes from the TU-wide `label_count` | local (no `.globl`) |

The `<n>` suffix keeps two statics with the same name apart, whether they are in
different blocks of one function or in different functions.

### Data emission

All data is emitted **after the last function**, in this order:

1. Initialized file-scope definitions, in translation-unit order.
2. Initialized block-scope statics, in the order they were met.
3. Zero-fill objects: uninitialized definitions and uninitialized statics, in the
   same two orders.

```
	.section	__DATA,__data
	.globl	_g                          ; not for static / block-scope statics
	.p2align	2                       ; 3 for long
_g:
	.long	5                           ; .quad for long

	.globl	_z
.zerofill __DATA,__bss,_z,4,2           ; size 4/8, alignment 2/3 (log2)
```

- An `int` value is emitted truncated to 32 bits, as a signed decimal.
- An object that is only declared `extern` (no definition anywhere in the
  translation unit) emits nothing.

### Access sequences

A defined object (file-scope definition or block-scope static) is addressed
page-relative through `x9`:

```
	adrp	x9, _g@PAGE
	ldr	w0, [x9, _g@PAGEOFF]            ; or str; x0 for long
```

An `extern` object with no definition in the translation unit goes through the
GOT:

```
	adrp	x9, _g@GOTPAGE
	ldr	x9, [x9, _g@GOTPAGEOFF]
	ldr	w0, [x9]                        ; or str; x0 for long
```

`x9` is already the backend's address scratch register (`arm64_slot_access`
uses it for deep slots). Every access emits its whole sequence; nothing is cached
in `x9` between accesses.

---

## Code generation design (`src/codegen_arm64.c`)

### Variables

- `Arm64Local` gains:
  - `const char *symbol`: `NULL` for a frame slot, otherwise the symbol (`_x` or
    `_f.x.<n>`).
  - `int via_got`: `1` for an `extern`-only object.
- `CodeGenArm64` gains:
  - `Vec globals` (of `Arm64Local`, one per file-scope name).
  - `Vec statics` (of `Arm64Static`: symbol, `is_long`, `is_initialized`,
    `value`).
- `arm64_find_local` keeps searching `locals` innermost first. A new
  `arm64_find_var` falls back to `globals`. Locals, parameters and block-scope
  statics therefore shadow globals. `arm64_require_local` becomes
  `arm64_require_var`.
  - When the name is not found, it is a function designator used as a value, and
    is rejected with `function designator` (Phase 6).
- `arm64_var_access(cg, op, reg, var)` emits a load or store of `w<reg>`/`x<reg>`:
  - frame slot: `arm64_slot_access`
  - otherwise: one of the two sequences above
  - It replaces `arm64_slot_access` in the variable-reference, assignment,
    `++`/`--` and declaration-initializer paths. Parameter stores in the prologue
    stay on `arm64_slot_access`.
- `arm64_expr_is_long` uses `arm64_find_var` for `AST_VAR_REF` and assignments.

### File scope (`codegen_arm64_translation_unit`)

**Pre-pass**, before any function is emitted. For each `AST_DECLARATION`,
including each child of a file-scope `AST_DECL_LIST`:

1. Reject a type other than `int`/`long`/`long long`, or unsigned, with
   `<kind> type`, as in `arm64_declaration`.
2. Find or create the `globals` entry for the name. The first declaration fixes
   `is_long` (the parser makes later declarations agree).
3. Merge the declaration into the entry:
   - It is a **definition** if `storage_class != SC_EXTERN` or it has an
     initializer.
   - An initializer must be an `AST_INT_LITERAL` (the parser folds every
     integer file-scope initializer). Any other node is rejected with that
     node's construct name.
   - `static` on any declaration gives internal linkage.
4. After the pass:
   - An entry with no definition gets `via_got = 1`.
   - Entries with a definition are emitted as data after the last function.

The per-node loop then skips `AST_DECLARATION` and `AST_DECL_LIST`. Other
non-function nodes stay rejected by construct name, and `AST_TYPEDEF_DECL` is
still skipped.

### Block-scope statics (`arm64_declaration`)

- A `static` declaration (`storage_class & SC_STATIC`):
  - **No frame slot.** `arm64_prescan` skips static declarations, so the
    pre-scan and the emitter still agree.
  - **Symbol:** `_<func>.<name>.<n>`, where `<n>` is `cg->label_count++`.
  - **Initializer:** evaluated by `arm64_eval_const_init`, which mirrors
    `eval_const_init` in `codegen.c` and computes in `long`. With no
    initializer, the object is zero-filled.
  - **Bookkeeping:** pushed onto `locals` at the current scope depth, with its
    `symbol`, and recorded in `statics`.
  - **No code** is emitted at the declaration.
- `arm64_eval_const_init` accepts exactly what the x86 evaluator accepts, except
  `sizeof` (rejected with `sizeof`, Phase 6) and character literals (rejected with
  `character literal`, Phase 7). An unsigned integer literal is rejected with
  `unsigned integer literal`, as in expressions.
- **Errors:** the same messages as the x86 backend, in the same situations:

| Construct | Error |
|-----------|-------|
| Non-constant initializer | `error: initializer for block-scope static '<x>' must be a constant expression` |
| `/` or `%` by zero | `error: division by zero in initializer for static '<x>'` |

### Unchanged

- **x86 backends:** only `src/codegen_arm64.c` and `include/codegen_arm64.h`
  change.
- **Calls:** function symbols and calls are as in Stage 184. A global used as an
  argument is just another expression.

---

## Part — Test infrastructure

- `test/valid/arm64_tiers.txt`:
  - Add a `# Tier 5 — Phase 5 (stage 185)` section with the **60** entries
    below, one `5 <path>.c` line each.
  - Directories are still not listed.
- No runner changes. `ARM64_TIER` still defaults to `1`.
- **Rule for unexpected failures:** if a tier-5 candidate fails after
  implementation for a reason outside Phase 5 (a blocker the AST analysis
  missed), remove it from the manifest. List it, with its blocker, in the
  milestone. Do not widen the stage's scope to fix it.

---

## Tests

New target-neutral tests (they run on every target and join tier 5). The
expected values were checked with Apple clang (native arm64) and with the current
x86_64-macos backend.

1. **`declarations/test_global_long_compound_assign__1.c`**: 64-bit global loads
   and stores, plus `++`/`--`/`+=` on an `int` global.
   ```c
   /* A long global needs 64-bit loads and stores; an int global is updated
    * with ++, -- and compound assignment. */
   long big = 5000000000L;
   int count;

   int main(void) {
       big = big + 1;
       big -= 2;
       count += 3;
       count--;
       ++count;
       return big == 4999999999L && count == 3;
   }
   ```
   It avoids `++`/`--` on the `long`, because of the x86 bug under "Findings".
2. **`declarations/test_static_local_long_const_init__1.c`**: a `long` static
   whose constant initializer does not fit in 32 bits.
   ```c
   /* A long block-scope static with a constant-expression initializer is
    * evaluated at compile time and keeps its value between calls. */
   long next(void) {
       static long n = (1L << 40) + 2 * 3;
       n = n + 1;
       return n;
   }

   int main(void) {
       next();
       return next() == (1L << 40) + 8;
   }
   ```
3. **`declarations/test_extern_libc_global__1.c`**: the GOT path. `optind` is
   defined by the C library (libSystem on macOS, glibc on Linux, where the
   `-no-pie` link resolves it with a copy relocation). Its initial value is 1.
   ```c
   /* optind is defined by the C library, not in this file, so the ARM64
    * backend reaches it through the GOT.  Its initial value is 1. */
   extern int optind;

   int main(void) {
       return optind;
   }
   ```
4. **`functions/test_param_shadows_global__8.c`**: a parameter shadows a
   global.
   ```c
   /* A parameter shadows a global of the same name inside its function. */
   int x = 5;

   int f(int x) {
       return x;
   }

   int main(void) {
       return f(3) + x;
   }
   ```

---

## Tier 5 set (60 entries, from AST analysis of all of `test/valid`)

Every `test/valid` program not already in the manifest (797) was classified by
the highest roadmap phase among the constructs it uses:

- Each function definition's return and parameter types.
- Each called function's prototype: its types, and whether it is variadic.
- Every node of every function body: node kinds and the types of local
  declarations, plus `static` on a local.
- Every file-scope object and its initializer.
- Unsigned literal suffixes in the source.

52 programs need Phase 5 and nothing later. Two of them use a file-scope
declaration list. A further 4 programs need only Phase 4, and already compile and
pass natively. The Stage 184 analysis missed them; three of the four are `static`
or `static inline` functions. They join tier 5 instead of changing the recorded
tier-4 counts.

The 2 remaining Phase-4 programs are the x86-only macro tests
`test_pp_predef_x86_64_ifdef` and `test_target_platform_macros`, which are never
ARM64 entries.

| Directory | Phase 5 | Missed Phase 4 | New |
|-----------|---------|----------------|-----|
| declarations | 47 | — | 3 |
| functions | 4 | 4 | 1 |
| typedefs | 1 | — | — |
| **Total** | **52** | **4** | **4** |

Use the exact filenames, with `.c` appended, in the manifest.

- **declarations/:** test_block_static_const_expr_arith__0, test_block_static_const_expr_bitor__0, test_block_static_const_expr_complement__0, test_block_static_const_expr_enum__0, test_block_static_const_expr_logical_and__0, test_block_static_const_expr_logical_or__0, test_block_static_const_expr_persist__0, test_block_static_const_expr_relational__0, test_block_static_const_expr_shift__0, test_block_static_const_expr_ternary__0, test_block_static_init__83, test_block_static_nested__3, test_block_static_persist__3, test_block_static_separate_funcs__33, test_const_global__5, test_file_scope_const_expr_additive_shift_prec__0, test_file_scope_const_expr_arith__0, test_file_scope_const_expr_bitwise_or__0, test_file_scope_const_expr_complement__0, test_file_scope_const_expr_enum__0, test_file_scope_const_expr_multi_decl__0, test_file_scope_const_expr_neg__0, test_file_scope_const_expr_shift__0, test_file_scope_const_expr_sizeof_expr__0, test_file_scope_const_expr_sizeof_ptr__0, test_file_scope_const_expr_sizeof_struct__0, test_file_scope_const_expr_ternary__0, test_global_basic__7, test_global_init_basic__7, test_global_init_counter__12, test_global_init_mixed__12, test_global_init_multi_declarator__6, test_global_init_shadow__4, test_global_no_init_var__10, test_global_persist__2, test_global_shadow__3, test_global_var__10, test_global_var_add_assign__45, test_global_var_assign__45, test_global_var_sub_assign__45, test_global_zero_init__0, test_static_global_counter__3, test_static_global_obj__11, test_tentative_def_init_then_tentative__0, test_tentative_def_then_init__0, test_tentative_two_external__0, test_tentative_two_static__0
- **functions/ (Phase 5):** test_extern_obj_followed_by_def__5, test_extern_repeated_decl__88, test_void_fn_global__42, test_void_implicit_return__0
- **functions/ (missed Phase 4):** test_block_scope_fn_decl__0, test_callee_saved_r12_r15__0, test_static_func__13, test_static_inline__0
- **typedefs/:** test_typedef_file_scope__4
- **New:** declarations/test_global_long_compound_assign__1, declarations/test_static_local_long_const_init__1, declarations/test_extern_libc_global__1, functions/test_param_shadows_global__8

The `test_file_scope_const_expr_sizeof_*` tests use `sizeof` only in a file-scope
initializer. The parser folds that to an integer literal, so the backend never
sees the `sizeof`.

### Still out of scope

After this stage, 741 `test/valid` programs remain outside the manifest:

| Earliest phase | Files | With string literals |
|----------------|-------|----------------------|
| 6 | 347 | 3 |
| 7 | 263 | 72 |
| 8 | 96 | 0 |
| 9 | 33 | 17 |
| x86-only | 2 | — |

---

## Findings

**x86 defect (pre-existing, not fixed here):** `++`/`--` on a `long` variable
(local, block-scope static or global) computes in 32 bits. The x86 backend emits
`add eax, 1` / `sub eax, 1` followed by `movsxd rax, eax`. Counterexamples on
x86_64-macos:

- `long v = 5000000000L; v++;` gives `v != 5000000001L`.
- `long g = 4294967295L; g++;` gives `g != 4294967296L`.

The ARM64 backend computes these correctly, using `add x0, x0, #1`. This should
become `docs/defects/ClaudeC99-defect-3-…` for a follow-up x86 stage. Until then,
target-neutral tests must avoid `++`/`--` on `long` values outside the 32-bit range.

---

## Roadmap changes

Update `docs/outlines/arm64-macos-backend-roadmap.md` with this spec:

- **Phase 5:**
  - Retitle it "Global Variables and Static Locals".
  - Add a "Stage 185 scope" paragraph.
  - Correct the data-layout table:
    - uninitialized objects use `.zerofill`, not `.comm` (clang's
      `-fno-common` default);
    - a defined object is accessed with `ldr`/`str [x9, _x@PAGEOFF]`;
    - an `extern`-only object goes through `@GOTPAGE`/`@GOTPAGEOFF`.
  - Move string literals out.
- **Phase 6:** add string literals (`__TEXT,__cstring` plus `.asciz`, with the
  address loaded by `adrp`/`add`) to its goal.
- **Tier-to-category mapping:** row 5 becomes "Phase-5 files from all of
  `test/valid` (60 entries; see Stage 185 spec)".
- **Open items:** add the x86 `long` `++`/`--` defect.

---

## `src/version.c`

`VERSION_STAGE "01850000"`.

---

## Acceptance criteria

1. **Native ARM64:** on macOS ARM64,
   `TARGET=arm64-macos ARM64_TIER=5 ./test/valid/run_tests.sh` reports
   **564 of 1305 in scope** (504 through tier 4 + 60 tier-5), with **564/564
   passing natively**. `ARM64_TIER=4` still gives 504/504, `ARM64_TIER=3`
   439/439, `ARM64_TIER=2` 73/73 and `ARM64_TIER=1` 5/5.
   - Any manifest removal under the "unexpected failures" rule lowers these
     counts; record it in the milestone.
2. **Default macOS suite** (`x86_64-macos`, Rosetta): all portable tests pass
   (2178 + 4 new valid = 2182).
3. **`test_arm64_skeleton_asm`** still passes. Its probe is a `double` local
   (Phase 8).
4. **Linux-target `.asm`:** byte-identical to Stage 184 for all test sources,
   apart from `__TIME__`.
   - Both sides must come from compilers built the same way: the Stage 184 C2
     against the Stage 185 C2, or two clang-built compilers. See the Stage 184
     self-compilation report.
5. **macOS self-host** (`./build.sh --mode=self-host`) passes C0→C1→C2. The
   expanded `src/codegen_arm64.c` must self-compile.
6. **Linux self-host:** still pending. Record the status.

## Out of scope

- Everything listed under "Still rejected", including string literals (now Phase 6)
- Address constants in initializers (`int *p = &x;`) and aggregate globals (Phase 6)
- Thread-local storage, `__attribute__`s and section placement
- Placing `const` objects in a read-only section (they go in `__DATA,__data`)
- Fixing the x86 `long` `++`/`--` defect or defect 2 (separate stages)
