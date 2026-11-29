# Self-Compilation Diagnostic Report

## Issues found during stage 185.01 self-hosting test (x86 defects 2 and 3)

None. The x86 fixes for defects 2 and 3 in `src/codegen.c` (64-bit `case`
values, mixed-width `?:` sign extension, `long` `++`/`--`) self-compiled on
the first attempt. The same harmless `ld` warnings as earlier stages appear
when linking C1/C2.

Linux-target `.asm` from the stage 185.01 C2 was compared against the stage
185 C2's. Differences:

- `test_long_prefix_dec__41`: `sub eax, 1` + `movsxd` becomes `sub rax, 1`
  (defect 3 fix, intended).
- The 4 new defect tests are additions; `__DATE__`/`__TIME__` strings differ.
- `test_enum_const_expr_complement__0`: the self-hosted C2 now emits
  `mov eax, -1`, matching the AppleClang-built C0 byte for byte. Earlier
  self-hosted compilers emitted `mov eax, 4294967295`. This "host-dependent
  output" was really ClaudeC99 miscompiling its own source through one of
  the fixed bugs, so it is gone: same-kind compilers are no longer needed
  for `.asm` comparisons of this test.

The Linux x86-64 self-host remains **pending** (not runnable from this
host).

## Result (stage 185.01, macOS ARM64 host)

**Date:** 2026-11-29
**Method:** `./build.sh --mode=self-host` (macOS ARM64; C1/C2 via Rosetta 2)

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` (arm64) | `00.03.01850100.01355` | `AppleClang_21_0_0_21000101` | 2186 portable |
| C1 | `build/ccompiler-c1` (x86_64 Mach-O) | `00.03.01850100.01356` | `ClaudeC99_v00_03_01850100_01355` | 2186 portable |
| C2 | `build/ccompiler-c2` (x86_64 Mach-O) | `00.03.01850100.01357` | `ClaudeC99_v00_03_01850100_01356` | 2186 portable |

Native ARM64 tier runs (`TARGET=arm64-macos`, C2): `ARM64_TIER=1` 5/5,
`ARM64_TIER=2` 73/73, `ARM64_TIER=3` 441/441, `ARM64_TIER=4` 506/506,
`ARM64_TIER=5` 567/567.
System-include, optional-library, and build-tool suites are Linux-only and
were not run.

---

## Issues found during stage 185 self-hosting test

One issue, found by the bootstrap and fixed:

- **C0 → C1 failed on a typedef-name pointer-to-pointer cast.** The new
  file-scope pre-pass in `src/codegen_arm64.c` read declarations with
  `*(ASTNode **)vec_get(&decls, i)`. C0 built and passed all 2182
  portable tests (checkpoint commit `deaa980`), but C0 then rejected
  `src/codegen_arm64.c` with
  `codegen_arm64.c:1282:56: error: expected expression, got ')'`.
  ClaudeC99 cannot parse a cast to a typedef name followed by `**`, while a
  cast such as `(const char **)` parses fine. The fix (`7403a55`) drops
  the cast and relies on implicit `void *` conversion
  (`ASTNode **pd = vec_get(&decls, i); ASTNode *d = *pd;`) at both sites.
  ARM64 tier 5 was re-verified (564/564) before re-running the bootstrap.
  The parser limitation itself is still open.

The second run self-compiled cleanly. The self-hosted C2 (x86_64 Mach-O
under Rosetta 2) drove the native ARM64 tier runs:
`TARGET=arm64-macos ARM64_TIER=5` gives 564 tests in scope, 564/564
passing natively. The same harmless `ld` warnings as stages 180–184
(`pointer not aligned`, `no platform load command`) appear when linking
C1/C2.

Linux-target `.asm` for all test sources was compared against the stage
184 baseline produced by the stage 184 C2. With the stage 185 C2, the
output is byte-identical except for the `__DATE__`/`__TIME__` strings in
`test_predefined_macro_date__0` and `test_predefined_macro_time__0`. The
4 new stage 185 tests are additions. `test_sizeof_int__4` also showed a
difference, but that name is shared by `test/valid/misc/` and
`test/valid/expressions/`, so the flat output directory keeps whichever
was compiled last. Compiled separately, the `misc/` file matches the
baseline exactly.

The Linux x86-64 self-host remains **pending** (not runnable from this
host).

## Result (stage 185, macOS ARM64 host)

**Date:** 2026-11-28
**Method:** `./build.sh --mode=self-host` (macOS ARM64; C1/C2 via Rosetta 2)

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` (arm64) | `00.03.01850000.01349` | `AppleClang_21_0_0_21000101` | 2182 portable |
| C1 | `build/ccompiler-c1` (x86_64 Mach-O) | `00.03.01850000.01350` | `ClaudeC99_v00_03_01850000_01349` | 2182 portable |
| C2 | `build/ccompiler-c2` (x86_64 Mach-O) | `00.03.01850000.01351` | `ClaudeC99_v00_03_01850000_01350` | 2182 portable |

Native ARM64 tier runs (`TARGET=arm64-macos`, C2): `ARM64_TIER=1` 5/5,
`ARM64_TIER=2` 73/73, `ARM64_TIER=3` 439/439, `ARM64_TIER=4` 504/504,
`ARM64_TIER=5` 564/564.
System-include, optional-library, and build-tool suites are Linux-only and
were not run.

---

## Issues found during stage 184 self-hosting test

None. The expanded ARM64 backend `src/codegen_arm64.c` (parameter slots
and prologue stores, direct calls with Apple natural-size stack-argument
packing, `void` functions and `return;`, and the void-result checks)
self-compiled on the first attempt with no source changes during the
bootstrap. The self-hosted C2 (x86_64 Mach-O under Rosetta 2) was used to
drive the native ARM64 tier runs: `TARGET=arm64-macos ARM64_TIER=4` gives
504 of 1301 tests in scope, 504/504 passing natively. The same harmless
`ld` warnings as stages 180–183 (`pointer not aligned`, `no platform load
command`) appear when linking C1/C2.

Linux-target `.asm` for all test sources was compared against a stage 183
baseline produced by the stage 183 C2. With the stage 184 C2, the output
is byte-identical except `test_predefined_macro_time__0` (the `__TIME__`
string). Observation (pre-existing, not caused by this stage): a compiler
built by AppleClang emits `mov eax, -1` for
`test_enum_const_expr_complement__0` where a self-hosted compiler emits
the equivalent `mov eax, 4294967295`, so the comparison must use
compilers built the same way.

The Linux x86-64 self-host remains **pending** (not runnable from this
host).

## Result (stage 184, macOS ARM64 host)

**Date:** 2026-11-22
**Method:** `./build.sh --mode=self-host` (macOS ARM64; C1/C2 via Rosetta 2)

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` (arm64) | `00.03.01840000.01340` | `AppleClang_21_0_0_21000101` | 2178 portable |
| C1 | `build/ccompiler-c1` (x86_64 Mach-O) | `00.03.01840000.01341` | `ClaudeC99_v00_03_01840000_01340` | 2178 portable |
| C2 | `build/ccompiler-c2` (x86_64 Mach-O) | `00.03.01840000.01342` | `ClaudeC99_v00_03_01840000_01341` | 2178 portable |

Native ARM64 tier runs (`TARGET=arm64-macos`, C2): `ARM64_TIER=1` 5/5,
`ARM64_TIER=2` 73/73, `ARM64_TIER=3` 439/439, `ARM64_TIER=4` 504/504.
System-include, optional-library, and build-tool suites are Linux-only and
were not run.

---

## Issues found during stage 183 self-hosting test

None. The expanded ARM64 backend `src/codegen_arm64.c` (comparisons,
short-circuit logical operators, `?:`, all loops, `switch` dispatch,
`goto`/labels, and the jump, switch and user-label stacks built on `Vec`)
self-compiled on the first attempt with no source changes during the
bootstrap. The self-hosted C2 (x86_64 Mach-O under Rosetta 2) was used to
drive the native ARM64 tier runs: `TARGET=arm64-macos ARM64_TIER=3` gives
439 of 1297 tests in scope, 439/439 passing natively. The same harmless
`ld` warnings as stages 180–182 (`pointer not aligned`, `no platform load
command`) appear when linking C1/C2.

The Linux x86-64 self-host remains **pending** (not runnable from this
host). The Linux-target `.asm` byte-identity check against stage 182 was
**skipped** this stage at the user's direction.

## Result (stage 183, macOS ARM64 host)

**Date:** 2026-11-18
**Method:** `./build.sh --mode=self-host` (macOS ARM64; C1/C2 via Rosetta 2)

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` (arm64) | `00.03.01830000.01333` | `AppleClang_21_0_0_21000101` | 2174 portable |
| C1 | `build/ccompiler-c1` (x86_64 Mach-O) | `00.03.01830000.01334` | `ClaudeC99_v00_03_01830000_01333` | 2174 portable |
| C2 | `build/ccompiler-c2` (x86_64 Mach-O) | `00.03.01830000.01335` | `ClaudeC99_v00_03_01830000_01334` | 2174 portable |

Native ARM64 tier runs (`TARGET=arm64-macos`, C2): `ARM64_TIER=1` 5/5,
`ARM64_TIER=2` 73/73, `ARM64_TIER=3` 439/439. System-include,
optional-library, and build-tool suites are Linux-only and were not run.

---

## Issues found during stage 182 self-hosting test

None. The expanded ARM64 backend `src/codegen_arm64.c` (locals table on
the existing `Vec` utility, scope stack, stack-machine binary operators,
`movz`/`movk` literal loading, `snprintf`/`strtoul`) self-compiled on the
first attempt with no source changes during the bootstrap. The
self-hosted C2 (x86_64 Mach-O under Rosetta 2) was used to drive the
native ARM64 tier-2 run: `TARGET=arm64-macos ARM64_TIER=2` gives 73 of
1293 tests in scope, 73/73 passing natively. The same harmless `ld`
warnings as stages 180–181 (`pointer not aligned`, `no platform load
command`) appear when linking C1/C2.

The Linux x86-64 self-host remains **pending** (not runnable from this
host); Linux-target `.asm` for all test sources was verified
byte-identical to stage 181 (1706 sources with output, 0 differences).

## Result (stage 182, macOS ARM64 host)

**Date:** 2026-11-15
**Method:** `./build.sh --mode=self-host` (macOS ARM64; C1/C2 via Rosetta 2)

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` (arm64) | `00.03.01820000.01323` | `AppleClang_21_0_0_21000101` | 2170 portable |
| C1 | `build/ccompiler-c1` (x86_64 Mach-O) | `00.03.01820000.01324` | `ClaudeC99_v00_03_01820000_01323` | 2170 portable |
| C2 | `build/ccompiler-c2` (x86_64 Mach-O) | `00.03.01820000.01325` | `ClaudeC99_v00_03_01820000_01324` | 2170 portable |

Native ARM64 tier runs (`TARGET=arm64-macos`): `ARM64_TIER=1` 5/5,
`ARM64_TIER=2` 73/73. System-include, optional-library, and build-tool
suites are Linux-only and were not run.

---

## Issues found during stage 181 self-hosting test

None. The new ARM64 backend module `src/codegen_arm64.c` (added to
`build.sh` `SRC_FILES` and `CMakeLists.txt`) uses only constructs already
exercised by the compiler's own sources — a `switch` over `ASTNodeType`
returning string literals, `fprintf`, `strtol`, and simple loops — and
self-compiled on the first attempt. A C1 built by the bootstrap emitted
ARM64 code for `return 42` that assembled with `clang -arch arm64` and ran
natively with exit code 42. The self-host exercised the `x86_64-macos`
target (C1/C2 run under Rosetta 2); no source changes were needed during
the bootstrap. The same harmless `ld` warnings as stage 180 (`pointer not
aligned`, `no platform load command`) appear when linking C1/C2.

The Linux x86-64 self-host remains **pending** (not runnable from this
host); Linux-target `.asm` for all test sources was verified byte-identical
to stage 180.

## Result (stage 181, macOS ARM64 host)

**Date:** 2026-11-15
**Method:** `./build.sh --mode=self-host` (macOS ARM64; C1/C2 via Rosetta 2)

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` (arm64) | `00.03.01810000.01314` | `AppleClang_21_0_0_21000101` | 2166 portable |
| C1 | `build/ccompiler-c1` (x86_64 Mach-O) | `00.03.01810000.01315` | `ClaudeC99_v00_03_01810000_01314` | 2166 portable |
| C2 | `build/ccompiler-c2` (x86_64 Mach-O) | `00.03.01810000.01316` | `ClaudeC99_v00_03_01810000_01315` | 2166 portable |

Native ARM64 tier run (`TARGET=arm64-macos`, `ARM64_TIER=1`): 5/5 pass.
System-include, optional-library, and build-tool suites are Linux-only
and were not run.

---

## Issues found during stage 180 self-hosting test

First self-host run on a **macOS ARM64** host: C0 is AppleClang-built
(native arm64); C1 and C2 are x86-64 Mach-O binaries produced by the
`x86_64-macos` target and run under Rosetta 2. Issues found and fixed
during the stage (before the self-host run):

- **Shared-library data access (codegen).** Mach-O cannot reach data
  defined in a dylib (e.g. libSystem's `__stdoutp`/`__stderrp`) with a
  direct RIP-relative reference; ld fails with "does not have address".
  On the macOS target, `extern` data objects are now accessed through the
  GOT (`wrt ..gotpcrel`). The compiler's own sources use `stderr`, so
  this was required for self-hosting. Linux output is unchanged.
- **Stub headers / predefined macros.** `__APPLE__`/`__MACH__` are now
  predefined for `x86_64-macos`, and `test/include` `stdio.h`/`errno.h`
  map to the macOS libc names. A self-hosted macOS binary therefore
  auto-detects the `x86_64-macos` target.
- **No `timeout` on macOS.** `build.sh` and the test runners use a
  portable `run_timeout` (timeout → gtimeout → perl alarm).

No source changes were needed during the bootstrap itself. Linker
warnings (not errors) were observed when linking C1/C2:
`pointer not aligned` in pointer tables in `peephole.o`/`codegen.o` (data
directives are not 8-byte aligned) and `no platform load command`
(NASM Mach-O objects carry no `LC_BUILD_VERSION`). Both are harmless on
x86-64 and are follow-up items.

The Linux x86-64 self-host for stage 180 is **pending** (not runnable
from this host); Linux-target `.asm` for all test sources was verified
byte-identical to stage 179.

## Result (stage 180, macOS ARM64 host)

**Date:** 2026-11-15
**Method:** `./build.sh --mode=self-host` (macOS ARM64; C1/C2 via Rosetta 2)

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` (arm64) | `00.03.01800000.01306` | `AppleClang_21_0_0_21000101` | 2163 portable |
| C1 | `build/ccompiler-c1` (x86_64 Mach-O) | `00.03.01800000.01307` | `ClaudeC99_v00_03_01800000_01306` | 2163 portable |
| C2 | `build/ccompiler-c2` (x86_64 Mach-O) | `00.03.01800000.01308` | `ClaudeC99_v00_03_01800000_01307` | 2163 portable |

System-include, optional-library, and build-tool suites are Linux-only
and were not run.

---

## Stage 179 self-hosting test — deferred

**Date:** 2026-11-15
**Method:** not run (`./build.sh --mode=self-host` deferred to a Linux host)

Stage 179 was implemented on a macOS ARM64 host, where the self-host cycle
cannot run yet: macOS has no `timeout` command (used by `build.sh` and the
test runners), and the test runners are still ELF/Linux-only (Phase 0C,
stage 180). A macOS self-build via `--target=x86_64-macos` would also fail
to link because the `test/include` stub headers use glibc-only symbol
names (`stderr`, `__errno_location`).

Substitute verification on this host:

- Linux-target regression: every test source and every compiler source
  not modified this stage compiled with `--target=x86_64-linux` produced
  `.asm` byte-identical to the pre-change compiler (sole difference: the
  `__TIME__` test).
- macOS target: 1282/1286 `test/valid` programs pass under Rosetta 2
  (4 link failures from glibc-only stub header names).

| Step | Binary | Version | Tests |
|------|--------|---------|-------|
| C0 | `build/ccompiler` (AppleClang) | `00.03.01790000.01300` | Linux asm byte-identical; 1282/1286 valid via Rosetta |
| C1 | — | — | deferred to Linux |
| C2 | — | — | deferred to Linux |

---

## Issues found during stage 176 self-hosting test

None. The fix adds one new branch to `parse_statement` (`src/parser.c`) that
checks for `TOKEN_SEMICOLON` and returns an empty `AST_BLOCK` — the same
no-op node already produced by the existing `asm` statement path. This uses
only a token-type comparison, `lexer_next_token`, and `parser_node`, all
already exercised throughout the parser; no new headers, no VLAs, no `//`
comments. The compiler's own source contains no bare `;` null statements, so
the new branch is reachable via existing test coverage but not exercised
during self-compilation. All 2077 portable tests + 194 system-include tests
+ 2 optional-library tests + 5 build-tool tests passed at C0, C1, and C2
with no source changes needed during bootstrap.

## Result (stage 176)

**Date:** 2026-07-06
**Method:** `./build.sh --mode=self-host`

| Step | Binary | Version | Tests |
|------|--------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.03.01760000.01285` | 2077 portable + 194 sysinclude + 2 optional + 5 build-tool |
| C1 | `build/ccompiler-c1` | `00.03.01760000.01286` | 2077 portable + 194 sysinclude + 2 optional + 5 build-tool |
| C2 | `build/ccompiler-c2` | `00.03.01760000.01287` | 2077 portable + 194 sysinclude + 2 optional + 5 build-tool |

---

## Issues found during stage 175 self-hosting test

None. The fix reorders two existing branches in `parse_parameter_declaration`
(`src/parser.c`) so the `d.is_array` check runs before the `d.pointer_count > 0`
check, adding one `type_pointer()` call on top of the already-applied declared
stars. This uses only pointer assignment and a function call already present
in the surrounding code — no new headers, no VLAs, no `//` comments, nothing
outside the C89/C99 subset handled by C0. All 2075 portable tests + 192
system-include tests + 2 optional-library tests + 5 build-tool tests passed
at C0, C1, and C2 with no source changes needed during bootstrap.

## Result (stage 175)

**Date:** 2026-07-05
**Method:** `./build.sh --mode=self-host`

| Step | Binary | Version | Tests |
|------|--------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.03.01750000.01279` | 2075 portable + 192 sysinclude + 2 optional + 5 build-tool |
| C1 | `build/ccompiler-c1` | `00.03.01750000.01280` | 2075 portable + 192 sysinclude + 2 optional + 5 build-tool |
| C2 | `build/ccompiler-c2` | `00.03.01750000.01281` | 2075 portable + 192 sysinclude + 2 optional + 5 build-tool |

---

## Issues found during stage 174 self-hosting test

None. Stage 174 is a pure `bin/cc99` shell-script change (tri-state
`include_mode` replacing the boolean `use_sysinclude`, new `--testinclude`
flag, platform-based default selection) plus a `src/version.c` bump and
two new `test/build_tool/` fixtures — no C source paths exercised by the
self-hosted compiler are affected, since `bin/cc99` is not itself part of
the bootstrap. All 2074 portable tests + 191 system-include tests + 2
optional-library tests + 5 build-tool tests passed at C0, C1, and C2 with
no source changes needed during bootstrap. (Fixed one unrelated item found
along the way: a stale, gitignored `test/build_tool/test_cmake_hello/build/`
directory left over from a prior local run — referencing an old path in its
cached `CMakeCache.txt` — was removed so the cmake test could run cleanly;
this was pre-existing on master before this stage and unrelated to the
`--sysinclude`/`--testinclude` change.)

## Result (stage 174)

**Date:** 2026-07-03
**Method:** `./build.sh --mode=self-host`

| Step | Binary | Version | Tests |
|------|--------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.03.01740000.01273` | 2074 portable + 191 sysinclude + 2 optional + 5 build-tool |
| C1 | `build/ccompiler-c1` | `00.03.01740000.01274` | 2074 portable + 191 sysinclude + 2 optional + 5 build-tool |
| C2 | `build/ccompiler-c2` | `00.03.01740000.01275` | 2074 portable + 191 sysinclude + 2 optional + 5 build-tool |

---

## Issues found during stage 173 self-hosting test

None. The `va_name` field added to `MacroDef` in `src/preprocessor.c`, the
new peek-for-`...`-after-identifier parsing branch, and the updated
`macro_define()` signature (one new `char *va_name` parameter, threaded
through 30 call sites plus 2 macro-expansion sites) use only `malloc`,
`free`, `strlen`, `strncmp`, pointer assignment, and ternary expressions —
all valid under the C89/C99 subset handled by C0. No new headers, no VLAs,
no `//` comments. All 2074 portable tests + 191 system-include tests +
2 optional-library tests passed at C0, C1, and C2 with no source changes
needed during bootstrap. (The pre-existing, unrelated `test_cmake_hello`
build-tool failure — present on master before this stage — is excluded
from `build.sh`'s test run, which covers portable + system-include +
optional-library only.)

## Result (stage 173)

**Date:** 2026-07-03
**Method:** `./build.sh --mode=self-host`

| Step | Binary | Version | Tests |
|------|--------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.03.01730000.01268` | 2074 portable + 191 sysinclude + 2 optional |
| C1 | `build/ccompiler-c1` | `00.03.01730000.01269` | 2074 portable + 191 sysinclude + 2 optional |
| C2 | `build/ccompiler-c2` | `00.03.01730000.01270` | 2074 portable + 191 sysinclude + 2 optional |

---

## Issues found during stage 172 self-hosting test

None. The new flag branches in `src/compiler.c` (`-std=*`/`-ansi`,
`-isystem`, `-w`) use only `strncmp`, `strcmp`, `realloc`, and integer
assignment — all valid under the C89/C99 subset handled by C0. No new
headers, no VLAs, no `//` comments. `bin/cc99` changes are pure shell
and do not affect the C compilation bootstrap. All 2072 portable tests +
189 system-include tests + 2 optional-library tests + 3 build-tool tests
passed at C0, C1, and C2 with no source changes needed during bootstrap.

## Result (stage 172)

**Date:** 2026-06-28
**Method:** `./build.sh --mode=self-host`

| Step | Binary | Version | Tests |
|------|--------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.03.01720000.01260` | 2072 portable + 189 sysinclude + 2 optional + 3 build-tool |
| C1 | `build/ccompiler-c1` | `00.03.01720000.01261` | 2072 portable + 189 sysinclude + 2 optional + 3 build-tool |
| C2 | `build/ccompiler-c2` | `00.03.01720000.01262` | 2072 portable + 189 sysinclude + 2 optional + 3 build-tool |

---

## Issues found during stage 171 self-hosting test

None. The new `g_verbose` global in `src/util.c` / `include/util.h`, the
`--help` branch and `-v`/`--verbose` branch in `src/compiler.c`, and the
conditional `if (g_verbose)` guard use only `strcmp`, `printf`, `free`,
and `extern int` — all valid under the C89/C99 subset handled by C0.
`bin/cc99` changes are pure shell and do not affect the C compilation
bootstrap. GCC emitted a `-Wunused-but-set-variable` warning for the
interim `int verbose = 0;` local variable; this was removed before the
self-host run. All 2072 portable tests + 189 system-include tests +
2 optional-library tests passed at C0, C1, and C2 with no source changes
needed during bootstrap.

## Result (stage 171)

**Date:** 2026-06-28
**Method:** `./build.sh --mode=self-host`

| Step | Binary | Version | Tests |
|------|--------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.03.01710000.01255` | 2072 portable + 189 sysinclude + 2 optional |
| C1 | `build/ccompiler-c1` | `00.03.01710000.01256` | 2072 portable + 189 sysinclude + 2 optional |
| C2 | `build/ccompiler-c2` | `00.03.01710000.01257` | 2072 portable + 189 sysinclude + 2 optional |

---

## Issues found during stage 170 self-hosting test

None. The two new flag branches (`-Wall`, `-Wextra`) in `src/compiler.c`
and the `g_warn_level` global in `src/util.c` / `include/util.h` use only
`strcmp`, integer comparison, and `extern int` — all valid under the C89/C99
subset handled by C0. No new headers, no VLAs, no `//` comments. All 2072
portable tests + 189 system-include tests + 2 optional-library tests passed
at C0, C1, and C2 with no source changes needed during bootstrap.

## Result (stage 170)

**Date:** 2026-06-27
**Method:** `./build.sh --mode=self-host`

| Step | Binary | Version | Tests |
|------|--------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.03.01700000.01249` | 2072 portable + 189 sysinclude + 2 optional |
| C1 | `build/ccompiler-c1` | `00.03.01700000.01250` | 2072 portable + 189 sysinclude + 2 optional |
| C2 | `build/ccompiler-c2` | `00.03.01700000.01251` | 2072 portable + 189 sysinclude + 2 optional |

---

## Issues found during stage 169 self-hosting test

None. The new `emit_debug_line` helper and the three `emit_debug` /
`debug_last_file` / `debug_last_line` fields on `CodeGen` use only
`fprintf`, `strcmp`, and integer comparisons — all available in the C89
subset handled by C0. Variable declarations appear at the top of their
enclosing blocks; no VLAs; no `//` comments. All 2072 portable tests +
189 system-include tests + 2 optional-library tests (test_sdl2_init,
test_zlib_compress) passed at C0, C1, and C2 with no source changes
needed during bootstrap.

## Result (stage 169)

**Date:** 2026-06-27
**Method:** `./build.sh --mode=self-host`

| Step | Binary | Version | Tests |
|------|--------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.03.01690000.01243` | 2072 portable + 189 sysinclude + 2 optional |
| C1 | `build/ccompiler-c1` | `00.03.01690000.01244` | 2072 portable + 189 sysinclude + 2 optional |
| C2 | `build/ccompiler-c2` | `00.03.01690000.01245` | 2072 portable + 189 sysinclude + 2 optional |

---

## Issues found during stage 168 self-hosting test

None. The new `pp_parse_jmp_label`, `pp_parse_label_def`, `match_dead_jump`,
and `replace_dead_jump` functions in `src/peephole.c` (pure string-parsing
logic, no new headers, C89-style variable declarations with `int len` declared
before use) and the expanded `g_builtin_patterns[6]` array compile cleanly
under C0. All 2071 portable tests + 188 system-include tests + 2
optional-library tests (test_sdl2_init, test_zlib_compress) passed at C0, C1,
and C2 with no source changes needed during bootstrap.

## Result (stage 168)

**Date:** 2026-06-24
**Method:** `./build.sh --mode=self-host`

| Step | Binary | Version | Tests |
|------|--------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.03.01680000.01236` | 2071 portable + 188 sysinclude + 2 optional |
| C1 | `build/ccompiler-c1` | `00.03.01680000.01237` | 2071 portable + 188 sysinclude + 2 optional |
| C2 | `build/ccompiler-c2` | `00.03.01680000.01238` | 2071 portable + 188 sysinclude + 2 optional |

---

## Issues found during stage 167 self-hosting test

None. The new `match_redundant_store` and `replace_redundant_store` functions
in `src/peephole.c` (pure string-parsing logic, no new headers, C89-style
variable declarations) and the expanded `g_builtin_patterns[5]` array compile
cleanly under C0. All 2070 portable tests + 187 system-include tests + 2
optional-library tests (test_sdl2_init, test_zlib_compress) passed at C0, C1,
and C2 with no source changes needed during bootstrap.

## Result (stage 167)

**Date:** 2026-06-23
**Method:** `./build.sh --mode=self-host`

| Step | Binary | Version | Tests |
|------|--------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.03.01670000.01230` | 2070 portable + 187 sysinclude + 2 optional |
| C1 | `build/ccompiler-c1` | `00.03.01670000.01231` | 2070 portable + 187 sysinclude + 2 optional |
| C2 | `build/ccompiler-c2` | `00.03.01670000.01232` | 2070 portable + 187 sysinclude + 2 optional |

---

## Issues found during stage 166 self-hosting test

None. The new `pp_parse_store_rbp`, `pp_parse_reload_rbp`,
`match_redundant_reload`, and `replace_redundant_reload` functions in
`src/peephole.c` (pure string-parsing logic, no new headers, C89-style
variable declarations) and the expanded `g_builtin_patterns[4]` array compile
cleanly under C0. All 2069 portable tests + 186 system-include tests + 2
optional-library tests (test_sdl2_init, test_zlib_compress) passed at C0, C1,
and C2 with no source changes needed during bootstrap.

## Result (stage 166)

**Date:** 2026-06-23
**Method:** `./build.sh --mode=self-host`

| Step | Binary | Version | Tests |
|------|--------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.03.01660000.01224` | 2069 portable + 186 sysinclude + 2 optional |
| C1 | `build/ccompiler-c1` | `00.03.01660000.01225` | 2069 portable + 186 sysinclude + 2 optional |
| C2 | `build/ccompiler-c2` | `00.03.01660000.01226` | 2069 portable + 186 sysinclude + 2 optional |

---

## Issues found during stage 165 self-hosting test

None. The new `pp_extract_reg`, `match_push_pop`, and `replace_push_pop`
functions in `src/peephole.c` (pure string-parsing logic, no new headers,
C89-style variable declarations) and the expanded `g_builtin_patterns[3]`
array compile cleanly under C0. All 2068 portable tests + 185 system-include
tests + 2 optional-library tests (test_sdl2_init, test_zlib_compress) passed
at C0, C1, and C2 with no source changes needed during bootstrap.

## Result (stage 165)

**Date:** 2026-06-22
**Method:** `./build.sh --mode=self-host`

| Step | Binary | Version | Tests |
|------|--------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.03.01650000.01219` | 2068 portable + 185 sysinclude + 2 optional |
| C1 | `build/ccompiler-c1` | `00.03.01650000.01220` | 2068 portable + 185 sysinclude + 2 optional |
| C2 | `build/ccompiler-c2` | `00.03.01650000.01221` | 2068 portable + 185 sysinclude + 2 optional |

---

## Issues found during stage 164 self-hosting test

None. The new `match_nop_move`/`replace_nop_move` functions in `src/peephole.c`
(pure string-comparison logic, no new includes) and the expanded
`g_builtin_patterns[2]` array compile cleanly under C0. All 2067 portable
tests + 184 system-include tests + 2 optional-library tests (test_sdl2_init,
test_zlib_compress) passed at C0, C1, and C2 with no source changes needed
during bootstrap.

## Result (stage 164)

**Date:** 2026-06-22
**Method:** `./build.sh --mode=self-host`

| Step | Binary | Version | Tests |
|------|--------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.03.01640000.01213` | 2067 portable + 184 sysinclude + 2 optional |
| C1 | `build/ccompiler-c1` | `00.03.01640000.01214` | 2067 portable + 184 sysinclude + 2 optional |
| C2 | `build/ccompiler-c2` | `00.03.01640000.01215` | 2067 portable + 184 sysinclude + 2 optional |

---

## Issues found during stage 163 self-hosting test

None. The parser validator extension (allowing `AST_CAST` with integer-0
operand for pointer globals) and the new codegen case in `codegen_add_global`
compile cleanly under C0. All 2066 portable tests + 183 system-include tests
+ 2 optional-library tests (test_sdl2_init, test_zlib_compress) passed at
C0, C1, and C2 with no source changes needed during bootstrap.

## Result (stage 163)

**Date:** 2026-06-21
**Method:** `./build.sh --mode=self-host`

| Step | Binary | Version | Tests |
|------|--------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.03.01630000.01207` | 2066 portable + 183 sysinclude + 2 optional |
| C1 | `build/ccompiler-c1` | `00.03.01630000.01208` | 2066 portable + 183 sysinclude + 2 optional |
| C2 | `build/ccompiler-c2` | `00.03.01630000.01209` | 2066 portable + 183 sysinclude + 2 optional |

---

## Issues found during stage 162 self-hosting test

None. The new test directory and companion files (`test_zlib_compress.c`,
`.require`, `.libs`, `.status`) and the version bump in `src/version.c`
compile cleanly under C0. All 2065 portable tests + 182 system-include tests
+ 2 optional-library tests (test_sdl2_init, test_zlib_compress) passed at
C0, C1, and C2 with no source changes needed during bootstrap.

## Result (stage 162)

**Date:** 2026-06-21
**Method:** `./build.sh --mode=self-host`

| Step | Binary | Version | Tests |
|------|--------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.03.01620000.01200` | 2065 portable + 182 sysinclude + 2 optional |
| C1 | `build/ccompiler-c1` | `00.03.01620000.01201` | 2065 portable + 182 sysinclude + 2 optional |
| C2 | `build/ccompiler-c2` | `00.03.01620000.01202` | 2065 portable + 182 sysinclude + 2 optional |

---

## Issues found during stage 161 self-hosting test

None. The one-line change in `src/codegen.c` (replacing `pointer_types_equal`
with `pointer_types_assignable` in the pointer comparison check) and the new
integration tests compile cleanly under C0. All 2065 portable tests + 182
system-include tests + 1 optional-library test (test_sdl2_init) passed at
C0, C1, and C2 with no source changes needed during bootstrap.

## Result (stage 161)

**Date:** 2026-06-21
**Method:** `./build.sh --mode=self-host`

| Step | Binary | Version | Tests |
|------|--------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.03.01610000.01194` | 2065 portable + 182 sysinclude + 1 optional |
| C1 | `build/ccompiler-c1` | `00.03.01610000.01195` | 2065 portable + 182 sysinclude + 1 optional |
| C2 | `build/ccompiler-c2` | `00.03.01610000.01196` | 2065 portable + 182 sysinclude + 1 optional |

---

## Issues found during stage 160 self-hosting test

None. All stage 160 changes (eval_const_primary sizeof(expr) path extension in
`src/parser.c`, cast-base arrow-access sizeof in `src/codegen.c`, new test
infrastructure in `test/integration_sysinclude/`, and `.require` check in
`test/integration/run_tests_sysinclude.sh`) compile cleanly under C0.
The new SDL2 integration test passes end-to-end (compile, assemble, link, run).
All 2063 portable tests + 180 system-include tests + 1 optional-library test
(test_sdl2_init) passed at C0, C1, and C2 with no source changes needed during
bootstrap.

## Result (stage 160)

**Date:** 2026-06-20
**Method:** `./build.sh --mode=self-host`

| Step | Binary | Version | Tests |
|------|--------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.03.01600000.01188` | 2063 portable + 180 sysinclude + 1 optional |
| C1 | `build/ccompiler-c1` | `00.03.01600000.01189` | 2063 portable + 180 sysinclude + 1 optional |
| C2 | `build/ccompiler-c2` | `00.03.01600000.01190` | 2063 portable + 180 sysinclude + 1 optional |

---

## Issues found during stage 159 self-hosting test

One bootstrap issue fixed: the `builtin_preamble` string in `src/preprocessor.c`
was originally written as two adjacent string literals (the existing preamble
plus the new `#define __attribute__(x)` and `#define __declspec(x)` lines).
ClaudeC99's char-array initializer path reads exactly one string literal and
does not concatenate adjacent ones, so C0 failed with
`error: expected ';', got string literal`. Fixed by merging all preamble
content into a single long string literal. All other Stage 159 changes
(array-parameter adjustment in function-pointer typedef param lists,
`__extension__` predefined macro, anonymous struct/union member skip in
struct/union bodies, `__asm__`/`asm` statement skip, trailing qualifier
consumption in `parse_parameter_declaration`) compiled cleanly under C0.
All 2239 tests (2061 portable + 178 system-include) passed at C0, C1, and C2
with no further source changes needed during bootstrap.

## Result (stage 159)

**Date:** 2026-06-20
**Method:** `./build.sh --mode=self-host`

| Step | Binary | Version | Tests |
|------|--------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.03.01590000.01181` | 2239/2239 |
| C1 | `build/ccompiler-c1` | `00.03.01590000.01182` | 2239/2239 |
| C2 | `build/ccompiler-c2` | `00.03.01590000.01183` | 2239/2239 |

---

## Issues found during stage 158 self-hosting test

None. The changes are confined to `src/preprocessor.c` (comment stripping in
`#if`/`#elif` condition text and in the `#define` replacement validation loop)
and `src/version.c`. All changes use only C99 features within the compiler's
own supported subset; no new structs, VLAs, or compound literals were
introduced. All 2056 tests passed at C0, C1, and C2 with no source changes
needed during bootstrap.

## Result (stage 158)

**Date:** 2026-06-20
**Method:** `./build.sh --mode=self-host`

| Step | Binary | Version | Tests |
|------|--------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.03.01580000.01173` | 2056/2056 |
| C1 | `build/ccompiler-c1` | `00.03.01580000.01174` | 2056/2056 |
| C2 | `build/ccompiler-c2` | `00.03.01580000.01175` | 2056/2056 |

---

## Issues found during stage 157 self-hosting test

Two bootstrap issues fixed.

**Issue 1 — struct aggregate initializer with function pointers:**
The original stage 157 implementation used a static aggregate initializer for
`g_builtin_patterns`: `static const PeepholePattern g_builtin_patterns[] = { { 1, match_zero_reg, replace_zero_reg } };`.
C0 does not support function-pointer initializers in struct aggregate literals
(`error: unsupported initializer for struct field 'matcher'`). Fixed by converting
to a runtime lazy-initialization pattern using a `g_builtin_patterns_ready` guard
and explicit field assignments inside `peephole_builtin_patterns()`.

**Issue 2 — pointer arithmetic via multi-level dereference generates wrong code in C0:**
`peephole_apply` passed `(const char **)(*lines + i)` to matcher and replacer
callbacks, where `lines` is `char ***`. C0's codegen loses element-type information
when the base pointer is obtained by dereferencing a pointer-to-pointer, generating
`add eax, ecx` (32-bit addition, no element-size scaling) instead of the correct
64-bit addition scaled by `sizeof(char*) = 8`. This produced a corrupt window
pointer → segfault in all C1 `-O2` tests.

Fixed by introducing a local `char **arr` variable refreshed to `*lines` at the
top of each while-loop iteration; `arr + i` uses a typed local and C0 generates
correct pointer arithmetic for it.

All 2053 tests passed at C0, C1, and C2 after both fixes.

## Result (stage 157)

**Date:** 2026-06-20
**Method:** `./build.sh --mode=self-host`

| Step | Binary | Version | Tests |
|------|--------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.03.01570000.01165` | 2053/2053 |
| C1 | `build/ccompiler-c1` | `00.03.01570000.01166` | 2053/2053 |
| C2 | `build/ccompiler-c2` | `00.03.01570000.01167` | 2053/2053 |

---

## Issues found during stage 156 self-hosting test

None. The change is confined to `src/optimize.c`: the dead-code scan loop
in the `AST_BLOCK` case of `optimize_stmt` gained two additional stop
conditions (`AST_CASE_SECTION` and `AST_DEFAULT_SECTION`), a minimal
one-line change with no new declarations, VLAs, or C99-only features.
All 2049 tests passed at C0, C1, and C2 with no source changes needed
during bootstrap.

## Result (stage 156)

**Date:** 2026-06-20
**Method:** `./build.sh --mode=self-host`

| Step | Binary | Version | Tests |
|------|--------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.03.01560000.01157` | 2049/2049 |
| C1 | `build/ccompiler-c1` | `00.03.01560000.01158` | 2049/2049 |
| C2 | `build/ccompiler-c2` | `00.03.01560000.01159` | 2049/2049 |

---

## Issues found during stage 155 self-hosting test

One bootstrap issue fixed: `include/peephole.h` originally used
`const char * const *` in the `PeepholeMatcher` and `PeepholeReplacer`
function pointer parameter types. The C0 compiler does not support `const`
after `*` in a parameter type, producing `error: expected ')', got 'const'`.
Fixed by simplifying to `const char **` in both the header and `src/peephole.c`.
Also, `src/peephole.c` was missing from `build.sh`'s `SRC_FILES` array,
causing the bootstrap linker to report `undefined reference to peephole_run_file`.
Both issues fixed; C0→C1→C2 verified with all 2045 tests passing at every stage.

## Result (stage 155)

**Date:** 2026-06-20
**Method:** `./build.sh --mode=self-host`

| Step | Binary | Version | Tests |
|------|--------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.03.01550000.01149` | 2045/2045 |
| C1 | `build/ccompiler-c1` | `00.03.01550000.01150` | 2045/2045 |
| C2 | `build/ccompiler-c2` | `00.03.01550000.01151` | 2045/2045 |

---

## Issues found during stage 154 self-hosting test

None. The change is confined to `src/optimize.c`: one new static helper
`is_terminal_stmt(ASTNode *node)` added before `optimize_stmt`, and the
`AST_BLOCK` case in `optimize_stmt` extended with `int j, k` declarations
and a scan-and-compact loop that frees dead siblings after terminal
statements up to the next label. All new code uses `/* */` comments,
places declarations at the top of the `case AST_BLOCK: {}` block before
any executable statements, and uses no VLAs — compatible with C0.
All 2042 tests passed at C0, C1, and C2 with no source changes needed
during bootstrap.

## Result (stage 154)

**Date:** 2026-06-20
**Method:** `./build.sh --mode=self-host`

| Step | Binary | Version | Tests |
|------|--------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.03.01540000.01139` | 2042/2042 |
| C1 | `build/ccompiler-c1` | `00.03.01540000.01140` | 2042/2042 |
| C2 | `build/ccompiler-c2` | `00.03.01540000.01141` | 2042/2042 |

---

## Issues found during stage 153 self-hosting test

None. The change is confined to `src/optimize.c`: one new static helper
`cast_value_safe(long val, TypeKind target, int target_unsigned)` added before
`sizeof_scalar_size`, and one new `AST_CAST` folding block added inside
`optimize_expr` between the `AST_SIZEOF_EXPR` block and the `AST_VAR_REF`
const-propagation block. All new code uses `/* */` comments, places
declarations before executable statements, and uses no VLAs — compatible
with C0. All 2037 tests passed at C0, C1, and C2 with no source changes
needed during bootstrap.

## Result (stage 153)

**Date:** 2026-06-20
**Method:** `./build.sh --mode=self-host`

| Step | Binary | Version | Tests |
|------|--------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.03.01530000.01133` | 2037/2037 |
| C1 | `build/ccompiler-c1` | `00.03.01530000.01134` | 2037/2037 |
| C2 | `build/ccompiler-c2` | `00.03.01530000.01135` | 2037/2037 |

---

## Issues found during stage 152 self-hosting test

None. The change is confined to `src/optimize.c`: a file-static `ConstEntry`
table (`g_const_table[64]`) and count (`g_const_count`) were added, along with
three new static helpers (`is_scalar_int_type`, `const_prop_lookup`, and the
`CONST_PROP_MAX` macro). The `AST_DECLARATION` case in `optimize_stmt` was
split from `AST_DECL_LIST` and extended to record eligible const scalars. The
`AST_BLOCK` case now saves and restores `g_const_count` for scope tracking.
`optimize_expr` got a new `AST_VAR_REF` substitution block before the final
`return node;`. `optimize_translation_unit` resets `g_const_count = 0` before
each function. All new code uses `/* */` comments, places declarations before
executable statements, and uses no VLAs — compatible with C0. All 2032 tests
passed at C0, C1, and C2 with no source changes needed.

## Result (stage 152)

**Date:** 2026-06-20
**Method:** `./build.sh --mode=self-host`

| Step | Binary | Version | Tests |
|------|--------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.03.01520000.01127` | 2032/2032 |
| C1 | `build/ccompiler-c1` | `00.03.01520000.01128` | 2032/2032 |
| C2 | `build/ccompiler-c2` | `00.03.01520000.01129` | 2032/2032 |

---

## Issues found during stage 151 self-hosting test

None. The change is confined to `src/optimize.c`: two new static helper
functions (`sizeof_scalar_size`, `make_sizeof_literal`) added before
`optimize_expr`, and two new folding blocks added inside `optimize_expr`
for `AST_SIZEOF_TYPE` and `AST_SIZEOF_EXPR`. One bootstrap-specific bug
was caught and fixed before committing: `ast_new` stores the `value`
pointer directly without copying, so the local `buf[16]` in
`make_sizeof_literal` must be duplicated with `util_strdup(buf)` to avoid
a dangling pointer. After that fix, all 2027 tests passed at C0, C1, and
C2 with no further source changes needed.

## Result (stage 151)

**Date:** 2026-06-19
**Method:** `./build.sh --mode=self-host`

| Step | Binary | Version | Tests |
|------|--------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.03.01510000.01123` | 2027/2027 |
| C1 | `build/ccompiler-c1` | `00.03.01510000.01124` | 2027/2027 |
| C2 | `build/ccompiler-c2` | `00.03.01510000.01125` | 2027/2027 |

---

## Issues found during stage 150 self-hosting test

None. The change is confined to `src/optimize.c`: three case blocks in
`optimize_stmt` are extended with constant-condition dead-branch checks for
`AST_IF_STATEMENT`, `AST_WHILE_STATEMENT`, and `AST_FOR_STATEMENT`. All new
code uses `strtol`, `ast_free`, `ast_new`, `ast_add_child`, and pointer
operations — all available in C0. New `{ }` case blocks declare `keep` /
`init` / `stmt` at the top before any executable statements, satisfying C0's
declaration-before-statement rule. No VLAs, no `//` comments, no new AST node
types, no parser changes, no codegen changes. All 2022 tests passed at C0, C1,
and C2 with no source changes needed.

## Result (stage 150)

**Date:** 2026-06-19
**Method:** `./build.sh --mode=self-host`

| Step | Binary | Version | Tests |
|------|--------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.03.01500000.01117` | 2022/2022 |
| C1 | `build/ccompiler-c1` | `00.03.01500000.01118` | 2022/2022 |
| C2 | `build/ccompiler-c2` | `00.03.01500000.01119` | 2022/2022 |

---

## Issues found during stage 149 self-hosting test

None. The change is confined to `src/optimize.c`: a new `AST_CONDITIONAL_EXPR`
folding block is inserted after the stage-147 boolean/logical simplification
block and before `return node` in `optimize_expr`. All new code uses `strtol`,
`ast_free`, and pointer operations — all available in C0. No VLAs, no `//`
comments, all declarations at the top of the `if` block. No new AST node types,
no parser changes, no codegen changes. All 2016 tests passed at C0, C1, and C2
with no source changes needed.

## Result (stage 149)

**Date:** 2026-06-19
**Method:** `./build.sh --mode=self-host`

| Step | Binary | Version | Tests |
|------|--------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.03.01490000.01111` | 2016/2016 |
| C1 | `build/ccompiler-c1` | `00.03.01490000.01112` | 2016/2016 |
| C2 | `build/ccompiler-c2` | `00.03.01490000.01113` | 2016/2016 |

---

## Issues found during stage 148 self-hosting test

None. The change is confined to `src/optimize.c`: a new `-(-x)` block is
inserted after the stage-147 `!!x` block and before the stage-145 algebraic
identity block in `optimize_expr`. All new code uses `strcmp`, `ast_free`, and
pointer operations — all available in C0. No VLAs, no `//` comments, all
declarations at the top of the `if` block. No new AST node types, no parser
changes, no codegen changes. All 2012 tests passed at C0, C1, and C2 with no
source changes needed.

## Result (stage 148)

**Date:** 2026-06-19
**Method:** `./build.sh --mode=self-host`

| Step | Binary | Version | Tests |
|------|--------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.03.01480000.01106` | 2012/2012 |
| C1 | `build/ccompiler-c1` | `00.03.01480000.01107` | 2012/2012 |
| C2 | `build/ccompiler-c2` | `00.03.01480000.01108` | 2012/2012 |

---

## Issues found during stage 147 self-hosting test

None. The change is confined to `src/optimize.c`: two new rule blocks are
inserted in `optimize_expr`. Task 1 (`!!x`) uses `ast_new`, `ast_add_child`,
`util_strdup`, and `strcmp` — all available in C0. Task 2 (binary boolean) uses
`strtol`, `strcmp`, `ast_new`, `ast_free`, and `util_strdup` — likewise
available in C0. No VLAs, no `//` comments, all declarations at the top of
their respective `if` blocks. No new AST node types, no parser changes, no
codegen changes. All 126 tests passed at C0, C1, and C2 with no source
changes needed.

## Result (stage 147)

**Date:** 2026-06-19
**Method:** `./build.sh --mode=self-host`

| Step | Binary | Version | Tests |
|------|--------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.03.01470000.01100` | 126/126 |
| C1 | `build/ccompiler-c1` | `00.03.01470000.01101` | 126/126 |
| C2 | `build/ccompiler-c2` | `00.03.01470000.01102` | 126/126 |

---

## Issues found during stage 146 self-hosting test

None. The change is confined to `src/optimize.c`: a new strength reduction
block is inserted after the algebraic identity block in `optimize_expr`. All
new code uses `strtol`, `snprintf`, `strcmp`, `ast_new`, `ast_free`, and
`util_strdup` — all available in C0. No VLAs, no `//` comments, all
declarations at the top of the `if` block. No new AST node types, no parser
changes, no codegen changes. All 2003 tests passed at C0, C1, and C2 with
no source changes needed.

## Result (stage 146)

**Date:** 2026-06-19
**Method:** `./build.sh --mode=self-host`

| Step | Binary | Version | Tests |
|------|--------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.03.01460000.01095` | 2003/2003 |
| C1 | `build/ccompiler-c1` | `00.03.01460000.01096` | 2003/2003 |
| C2 | `build/ccompiler-c2` | `00.03.01460000.01097` | 2003/2003 |

---

## Issues found during stage 145 self-hosting test

None. The change is confined to `src/optimize.c`: a new algebraic identity
block is inserted after the "Constant unary folding" block in `optimize_expr`.
All new code uses `strtol`, `strcmp`, `ast_new`, `ast_free`, and pointer
comparisons — all available in C0. No new AST node types, no parser changes,
no codegen changes. All 1998 tests passed at C0, C1, and C2 with no source
changes needed.

## Result (stage 145)

**Date:** 2026-06-19
**Method:** `./build.sh --mode=self-host`

| Step | Binary | Version | Tests |
|------|--------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.03.01450000.01089` | 1998/1998 |
| C1 | `build/ccompiler-c1` | `00.03.01450000.01090` | 1998/1998 |
| C2 | `build/ccompiler-c2` | `00.03.01450000.01091` | 1998/1998 |

---

## Issues found during stage 144 self-hosting test

None. The change is confined to `src/optimize.c`: the `~`-only unary block is
replaced with a unified block handling `-`, `+`, `!`, and `~`. All new code
uses `strtol`, `snprintf`, `strcmp`, `ast_new`, `ast_free`, and `util_strdup`
— all available in C0. No new AST node types, no parser changes, no codegen
changes. All 1992 tests passed at C0, C1, and C2 with no source changes needed.

## Result (stage 144)

**Date:** 2026-06-19
**Method:** `./build.sh --mode=self-host`

| Step | Binary | Version | Tests |
|------|--------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.03.01440000.01083` | 1992/1992 |
| C1 | `build/ccompiler-c1` | `00.03.01440000.01084` | 1992/1992 |
| C2 | `build/ccompiler-c2` | `00.03.01440000.01085` | 1992/1992 |

---

## Issues found during stage 143 self-hosting test

None. The change is confined to `src/optimize.c`: new folding rules inserted
into `optimize_expr` after the existing child-recursion loop. The new code uses
`strtol`, `snprintf`, `strcmp`, `ast_new`, `ast_free`, and `util_strdup` — all
available in C0. No new AST node types, no parser changes, no codegen changes.
The new integration tests compile and run correctly under C0, C1, and C2. All
1988 tests passed at C0, C1, and C2 with no source changes needed.

## Result (stage 143)

**Date:** 2026-06-19
**Method:** `./build.sh --mode=self-host`

| Step | Binary | Version | Tests |
|------|--------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.03.01430000.01077` | 1988/1988 |
| C1 | `build/ccompiler-c1` | `00.03.01430000.01078` | 1988/1988 |
| C2 | `build/ccompiler-c2` | `00.03.01430000.01079` | 1988/1988 |

---

## Issues found during stage 142 self-hosting test

One issue found during bootstrap: `src/optimize.c` was missing from
`build.sh`'s `SRC_FILES` array, causing a link failure (undefined reference
to `optimize_translation_unit`) when bootstrapping with the ClaudeC99 binary.
Fixed by adding `src/optimize.c` to `SRC_FILES` in `build.sh` (the same entry
already present in `CMakeLists.txt`). No other source changes needed. All 1982
tests passed at C0, C1, and C2.

## Result (stage 142)

**Date:** 2026-06-19
**Method:** `./build.sh --mode=self-host`

| Step | Binary | Version | Tests |
|------|--------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.03.01420000.01072` | 1982/1982 |
| C1 | `build/ccompiler-c1` | `00.03.01420000.01073` | 1982/1982 |
| C2 | `build/ccompiler-c2` | `00.03.01420000.01074` | 1982/1982 |

---

## Issues found during stage 141 self-hosting test

None. Stage 141 changes are confined to shell scripts (`bin/cc99` and
`test/run_all_tests.sh`) and `src/version.c`. No C source paths exercised by
the self-hosted compiler are affected. The `--sysinclude` flag is not used
during bootstrap (the bootstrap always uses `test/include` stubs). The
`run_all_tests.sh` change only adds a system-include section for Linux x86_64;
portable suite aggregation is unchanged. All 1982 tests passed at C0, C1, and
C2 with no source changes needed during the bootstrap.

## Result (stage 141)

**Date:** 2026-06-19
**Method:** `./build.sh --mode=self-host`

| Step | Binary | Version | Tests |
|------|--------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.03.14100000.01059` | 1982/1982 |
| C1 | `build/ccompiler-c1` | `00.03.14100000.01060` | 1982/1982 |
| C2 | `build/ccompiler-c2` | `00.03.14100000.01061` | 1982/1982 |

System include suite (Linux x86_64, informational): 99/99 pass — the former
`test_std_pointer_size_typedefs` failure was resolved post-stage-141 by adding
`__WCHAR_MAX__`/`__WCHAR_MIN__` predefined macros and `#include_next` support.

---

## Issues found during stage 140 self-hosting test

None. Stage 140 adds a single line in `parse_cast` (`src/parser.c`) to set
`cast->is_unsigned = !cast_type->is_signed`. The compiler's own source does
not use casts to unsigned typedef types in contexts where signedness affects
control flow, so the new path is dormant during bootstrap. All 1982 tests
passed at C0, C1, and C2 with no source changes needed during the bootstrap.

## Result (stage 140)

**Date:** 2026-06-19
**Method:** `./build.sh --mode=self-host`

| Step | Binary | Version | Tests |
|------|--------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.03.14000000.01052` | 1982/1982 |
| C1 | `build/ccompiler-c1` | `00.03.14000000.01053` | 1982/1982 |
| C2 | `build/ccompiler-c2` | `00.03.14000000.01054` | 1982/1982 |

---

## Issues found during stage 139 supplemental self-hosting test

One issue found during bootstrap: adjacent string literal concatenation in a
`static const char` initializer inside `src/preprocessor.c` (the built-in
preamble string). ClaudeC99 does not yet support adjacent string literal
concatenation, so the multi-line form was collapsed into a single long string
literal. No other source changes were needed. All 1979 tests passed at C0, C1,
and C2.

## Result (stage 139 supplemental)

**Date:** 2026-06-19
**Method:** `./build.sh --mode=self-host`

| Step | Binary | Version | Tests |
|------|--------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.03.13900000.01046` | 1979/1979 |
| C1 | `build/ccompiler-c1` | `00.03.13900000.01047` | 1979/1979 |
| C2 | `build/ccompiler-c2` | `00.03.13900000.01048` | 1979/1979 |

---

## Issues found during stage 139 self-hosting test

None. Stage 139 fixes three preprocessor expression evaluator gaps (integer
literal suffixes, function-like macros in `#if`, and ternary operator `?:` in
`#if`). All changes are confined to `src/preprocessor.c` and `src/version.c`.
The compiler's own source does not use any system headers or the newly supported
expression forms in `#if` conditions, so all new code paths are dormant during
bootstrap. All 1979 tests passed at C0, C1, and C2 with no source changes
needed during the bootstrap.

## Result (stage 139)

**Date:** 2026-06-19
**Method:** `./build.sh --mode=self-host`

| Step | Binary | Version | Tests |
|------|--------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.03.13900000.01041` | 1979/1979 |
| C1 | `build/ccompiler-c1` | `00.03.13900000.01042` | 1979/1979 |
| C2 | `build/ccompiler-c2` | `00.03.13900000.01043` | 1979/1979 |

---

## Issues found during stage 138 self-hosting test

None. Stage 138 adds `TOKEN_AUTO` and `TOKEN_REGISTER` keywords to the lexer,
`SC_AUTO` and `SC_REGISTER` to the `StorageClass` enum, and `is_register` to
`LocalVar`. The parser accepts `auto` and `register` at block scope (lowered to
automatic storage; `register` marks the variable so address-of is rejected) and
rejects both at file scope. The compiler's own source uses no `auto` or
`register` declarations, so all new code paths are dormant during bootstrap.
All 1970 tests passed at C0, C1, and C2 with no source changes needed during
the bootstrap.

## Result (stage 138)

**Date:** 2026-06-18

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.13800000.01031` | `GNU_13_3_0` | 1970/1970 |
| C1 | `build/ccompiler-c1` | `00.02.13800000.01032` | `ClaudeC99_v00_02_13800000_01031` | 1970/1970 |
| C2 | `build/ccompiler-c2` | `00.02.13800000.01033` | `ClaudeC99_v00_02_13800000_01032` | 1970/1970 |

---

## Issues found during stage 137 self-hosting test

None. Stage 137 adds `is_func_returning_fp`, `own_param_types`,
`own_param_count`, and `own_is_no_prototype` fields to the `ParsedDeclarator`
local struct in `src/parser.c`, extends `parse_declarator` to handle the
`(*name())(params)` form, and adds an `is_func_returning_fp` branch in
`parse_external_declaration`. It also fixes `func->full_type` assignment to
cover typedef'd pointer return types. The compiler's own source uses no
function-returning-function-pointer declarations, so all new code paths are
dormant during bootstrap. All 1965 tests passed at C0, C1, and C2 with no
source changes needed during the bootstrap.

## Result (stage 137)

**Date:** 2026-06-18

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.13700000.01023` | `GNU_13_3_0` | 1965/1965 |
| C1 | `build/ccompiler-c1` | `00.02.13700000.01024` | `ClaudeC99_v00_02_13700000_01023` | 1965/1965 |
| C2 | `build/ccompiler-c2` | `00.02.13700000.01025` | `ClaudeC99_v00_02_13700000_01024` | 1965/1965 |

---

## Issues found during stage 136 self-hosting test

None. Stage 136 fixes two cases in `sizeof_type_of_expr` in `src/codegen.c`:
adding a pointer/array guard in the `AST_BINARY_OP` branch, and adding an
`AST_STRING_LITERAL` case. The compiler's own source does not apply `sizeof`
to pointer-arithmetic binary expressions or string-literal sub-expressions, so
both new code paths are dormant during bootstrap. All 1961 tests passed at
C0, C1, and C2 with no source changes needed during the bootstrap.

## Result (stage 136)

**Date:** 2026-06-17

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.13600000.01016` | `GNU_13_3_0` | 1961/1961 |
| C1 | `build/ccompiler-c1` | `00.02.13600000.01017` | `ClaudeC99_v00_02_13600000_01016` | 1961/1961 |
| C2 | `build/ccompiler-c2` | `00.02.13600000.01018` | `ClaudeC99_v00_02_13600000_01017` | 1961/1961 |

---

## Issues found during stage 135 self-hosting test

None. Stage 135 adds three new fields to the `ParsedDeclarator` local struct
in `src/parser.c` (`is_ptr_to_array`, `ptr_to_array_length`,
`ptr_to_array_has_size`), extends the `parse_declarator` and
`parse_parameter_declaration` functions, and adds a `(void)` check in the
function-pointer parameter parsing path. The compiler's own source uses no
pointer-to-array parameters and no function parameters with the `name(args)`
function-type form, so all new code paths are dormant during bootstrap.
All 1951 tests passed at C0, C1, and C2 with no source changes needed
during the bootstrap.

## Result (stage 135)

**Date:** 2026-06-17

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.13500000.01009` | `GNU_13_3_0` | 1951/1951 |
| C1 | `build/ccompiler-c1` | `00.02.13500000.01010` | `ClaudeC99_v00_02_13500000_01009` | 1951/1951 |
| C2 | `build/ccompiler-c2` | `00.02.13500000.01011` | `ClaudeC99_v00_02_13500000_01010` | 1951/1951 |

---

## Issues found during stage 134 self-hosting test

None. Stage 134 adds `is_bitfield`, `bit_width`, `bit_offset`, and
`is_flexible_array` fields to `StructField` in `type.h`, and restructures the
struct body parser to handle bit-field packing and flexible array members. The
compiler's own source uses no bit-field or flexible array members, so all new
code paths are dormant during bootstrap. All 1946 tests passed at C0, C1, and
C2 with no source changes needed during the bootstrap.

## Result (stage 134)

**Date:** 2026-06-16

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.13400000.01001` | `GNU_13_3_0` | 1946/1946 |
| C1 | `build/ccompiler-c1` | `00.02.13400000.01002` | `ClaudeC99_v00_02_13400000_01001` | 1946/1946 |
| C2 | `build/ccompiler-c2` | `00.02.13400000.01003` | `ClaudeC99_v00_02_13400000_01002` | 1946/1946 |

---

## Issues found during stage 133 self-hosting test

None. Stage 133 adds `is_no_prototype` to `ASTNode` and `has_no_prototype` to
`FuncSig`. The compiler's own source never uses the no-prototype declaration
form `int f()` (all compiler-internal forward declarations use `(void)` or a
full prototype), so the new `is_no_prototype` flag is always 0 during bootstrap.
The two codegen changes (extending the `cvtss2sd` promotion check from
`is_variadic` to `is_variadic || is_no_prototype`) are only reached when
calling through a no-prototype declaration, which the compiler source never
does. All 1939 tests passed at C0, C1, and C2 with no source changes needed
during the bootstrap.

## Result (stage 133)

**Date:** 2026-06-16

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.13300000.00995` | `GNU_13_3_0` | 1939/1939 |
| C1 | `build/ccompiler-c1` | `00.02.13300000.00996` | `ClaudeC99_v00_02_13300000_00995` | 1939/1939 |
| C2 | `build/ccompiler-c2` | `00.02.13300000.00997` | `ClaudeC99_v00_02_13300000_00996` | 1939/1939 |

---

**Date:** 2026-06-08
**Stage:** stage-96 (compile multiple source files per invocation)
**Compiler:** `build/ccompiler` (C0, gcc-built → C1 → C2 via bootstrap)
**Method:** `./build.sh --mode=self-host` (added in stage 94):
archives previous named binaries, saves GCC-built binary as `ccompiler-c0`,
bootstraps C0 → C1 (each source module compiled by `ccompiler` with 300 s
timeout guard, assembled with `nasm -f elf64`, linked with `gcc -no-pie`),
runs full test suite, makes a checkpoint commit, then bootstraps C1 → C2
and runs the full test suite again. Named copies are saved as
`build/ccompiler-c0/c1/c2`; `build/ccompiler` is left as C2.

## Status

**Fully self-hosting.** C0 (the gcc-built compiler) compiles its own source
to produce C1; C1 compiles the same source to produce C2. All three pass the
entire **1412-test** suite (1306 compiler tests + 106 new Vec unit tests) with
no regressions, confirming the compiler reproduces a working copy of itself
and that the bootstrap has reached a stable fixed point.

Getting here took two passes. The first validation pass (this report's
earlier revision) surfaced and fixed seven real defects/limits — including a
silent AST-truncation bug that had invalidated an even earlier "self-hosting"
claim — and isolated the principal remaining blocker: struct/union by-value
parameters and returns, used pervasively by the lexer/parser `Token`
interface. That blocker was implemented in **stage 91-01**, after which a
second full bootstrap pass surfaced six more silent codegen bugs (all
struct-by-value or `sizeof` edge cases), which were fixed in **stage 92**.

## Why the very first report was wrong

The original report claimed all 10 modules "compiled cleanly" and that the
compiler was fully self-hosting. That conclusion was an artifact of the
measurement: it only checked that `ccompiler` emitted a `.asm` file and exited
0 for each module. It never **assembled**, **linked**, or **ran** the result.

Crucially, `ast_add_child` silently dropped any child beyond
`AST_MAX_CHILDREN` (64). Every translation unit accumulates its top-level
declarations as children of a single `AST_TRANSLATION_UNIT` node, so for a
real file like `compiler.c` (≫64 top-level decls) **everything past the 64th
declaration — including `main` — was discarded with no diagnostic.** The
resulting `.asm` was a small, truncated stub that happened to assemble, so the
old per-module check reported a false PASS.

A true bootstrap (compile → assemble → link → test) exposes the real picture.

## Pass 1 — blockers found and fixed during validation

These seven fixes kept the host (gcc-built) test suite green and got the
bootstrap from "truncated stub" to "halts only on struct-by-value".

| # | Symptom | Root cause | Fix |
|---|---------|------------|-----|
| 1 | `util.asm`: label `g_error_src_line` inconsistently redefined (NASM) | A global both *defined* in a TU and declared `extern` via its own header emitted both a label definition and an `extern` directive | `codegen_emit_externs`: suppress `extern` for any object also defined in the TU; dedupe repeated externs (`src/codegen.c`) |
| 2 | `main` and most top-level decls silently missing → link error `undefined reference to 'main'` | `ast_add_child` silently dropped children past the fixed `AST_MAX_CHILDREN` (64); translation units, large blocks, and big switches overflowed | `children` is now a lazily-allocated, doubling dynamic array (`include/ast.h`, `src/ast.c`); `for`-node builder appends via `ast_add_child` (`src/parser.c`) |
| 3 | `codegen.c`: too many string literals (max 256) | `MAX_STRING_LITERALS` sized for toy programs; `codegen.c` has ~750 literal occurrences (pool does not dedupe) | Raised default to 2048 (`include/constants.h`) |
| 4 | `compiler.c`: too many case/default labels in switch (max 64) | `MAX_SWITCH_LABELS` too small; `token_type_name()` switches over ~83 token kinds | Raised default to 256 (`include/constants.h`) |
| 5 | `codegen.c`: static local arrays not yet supported | Six block-scope `static const char *…[6]` register tables | Hoisted to file-scope `static` arrays (semantics unchanged) (`src/codegen.c`) |
| 6 | `codegen.c` / `compiler.c`: call to undefined function `strtol` | Stub `stdlib.h` did not declare `strtol`/`strtoul` | Added both declarations (`test/include/stdlib.h`) |
| 7 | `compiler.c`: `strcmp` arg "expected pointer, got integer" | The `T *name[]` parameter form (`char *argv[]`) mis-typed its element on subscript; only the `T **name` spelling works | Changed `main`'s signature to the equivalent `char **argv` (`src/compiler.c`) |

After fixes 1–7, modules `ast.c`, `ast_pretty_printer.c`, `codegen.c`,
`compiler.c`, `type.c`, `util.c`, and `version.c` compiled, assembled, and
linked cleanly; the bootstrap then halted in `lexer.c`.

## The principal blocker — struct by value (resolved in stage 91-01)

Pass 1 halted in `lexer.c`:

```
lexer.c:116: error: '.' applied to non-struct/union 'token'
```

The lexer/parser interface passes and returns the `Token` struct **by value**,
which the compiler did not yet support. Affected functions:

- `Token lexer_next_token(Lexer *lexer)` — returns `Token` by value (the core
  lexer → parser interface; `Token` is a large, memory-class struct).
- `static Token finalize(Token token)` — takes **and** returns `Token` by
  value (called from ~80 sites in `lexer.c`).
- `static Token parser_expect(Parser *parser, TokenType type)` — returns
  `Token` by value.

**Stage 91-01** resolved this by implementing the System V AMD64 struct/union
by-value calling convention: register-class aggregates (≤16 bytes) travel in
registers, memory-class aggregates (>16 bytes — `Token` among them) travel
through a hidden pointer. The work added `emit_struct_addr`,
`emit_struct_copy` (`rep movsb`), `compute_struct_ret_bytes`, and
`claim_struct_ret_temp`, plus a shared call-layout helper used by both call
sites and prologues. With this in place the bootstrap proceeded past
`lexer.c` and exercised `parser.c` and `preprocessor.c` end-to-end.

## Pass 2 — silent codegen bugs found once the bootstrap ran end-to-end

With struct-by-value working, a second full bootstrap pass (and running the
resulting C1) surfaced six more bugs that had been latent because no host test
exercised them. All six were fixed in **stage 92**:

| # | Bug | Fix area |
|---|-----|----------|
| 1 | Struct-by-value assignment via subscript (`arr[i] = struct_func()`) | `src/codegen.c` |
| 2 | Struct-by-value assignment via member-dot (`obj.m = struct_func()`) | `src/codegen.c` |
| 3 | Struct-by-value assignment via member-arrow (`ptr->m = struct_func()`) | `src/codegen.c` |
| 4 | Struct-by-value assignment via deref (`*ptr = struct_func()`) | `src/codegen.c` |
| 5 | `sizeof` of arrow-access array/struct/union members | `src/codegen.c` |
| 6 | `sizeof` of subscripted-struct members | `src/codegen.c` |

Stage 92 also added `MAX_CALL_LAYOUT_ITEMS` (`include/constants.h`), an
`is_static_linkage` field on `GlobalVar`, and `global` NASM directives for
non-static file-scope variables (so the bootstrap link resolves cross-module
symbols), and fixed `sizeof` of a string literal to return `strlen+1`.

## Issues found during stage 94 self-hosting test

| # | Symptom | Root cause | Fix |
|---|---------|------------|-----|
| 1 | `build.sh --mode=bootstrap` failed immediately: `error: include file not found: <stdio.h>` | Bootstrap script only passed `-I include` (project headers), not `-I test/include` (stub system headers). `bin/cc99` correctly appended `test/include` but `build.sh` did not mirror this. | Added `-I "$SCRIPT_DIR/test/include"` to `do_bootstrap_build` in `build.sh` |
| 2 | C1 and C2 showed `00000` as build number | `build.sh` never computed or passed `-DVERSION_BUILD`; cmake derives it from `git rev-list --count HEAD` at configure time but the bootstrap did not. | Added `git rev-list --count HEAD` computation and `-DVERSION_BUILD=${build_num}` to the compiler invocation in `do_bootstrap_build` (`build.sh`) |
| 3 | C1 and C2 reported identical version strings | No commit occurred between the C1 and C2 bootstrap runs, so both read the same git commit count. | Added a `git commit --allow-empty` checkpoint step after C1 passes in `--mode=self-host`; C2's build number is now always strictly greater than C1's |
| 4 | C0 and C1 reported identical version strings | No commit occurred between the cmake build and the first bootstrap run. | Added a `git commit --allow-empty` checkpoint step after C0 passes in `--mode=self-host`; C1's build number is now always strictly greater than C0's |
| 5 | BuiltBy token for C1/C2 omitted the build number (e.g. `ClaudeC99_v00_02_00940000` instead of `ClaudeC99_v00_02_00940000_00657`) | The regex in `do_bootstrap_build` matched only three dotted groups, discarding the fourth (build number). | Changed regex from `[0-9]+\.[0-9]+\.[0-9]+` to `[0-9]+\.[0-9]+\.[0-9]+\.[0-9]+` to capture all four version groups. |

After fixes 1–5, all modules compiled, all tests passed, and C0/C1/C2 each
carry a distinct version string and a BuiltBy token that names the exact
compiler version (including build number) that produced them.

## Issues found during stage 95-08 self-hosting test

Two bootstrap failures were surfaced and fixed.

| # | Symptom | Root cause | Fix |
|---|---------|------------|-----|
| 1 | C0→C1 bootstrap compilation of `lexer.c` failed: `error: expected expression, got 'char'` | `lexer_free` contained `char *s = *(char **)vec_get(&lexer->str_pool, i);` — C0 cannot parse the combined dereference-of-cast pattern `*(T **)expr` in a single initializer (same class of bug as stage 95-05 `*(ASTNode **)` fix). | Split into two statements: `char **pp = (char **)vec_get(...); free(*pp);` (`src/lexer.c`) |
| 2 | C1 crashed: `internal error: strbuf_append_char: capacity overflow` for any string literal of 9 or more characters | `strbuf_append_char` checked `b->cap > (size_t)-1 / 2` to guard the doubling. C0 emits `cqo; idiv` (signed division) for `(size_t)-1 / 2` — the `is_unsigned` flag is not propagated through cast expressions — giving `(-1)/2 = 0`, so any non-zero `b->cap` (e.g. 8 after the first reallocation) triggered the false overflow. The identical pattern was fixed in `vec_push` during stage 95-05. | Rewrote all three affected checks (`strbuf_append_char`, `strbuf_null_terminate`, `strbuf_append_n`) to copy `b->cap` and `(size_t)-1` to local `size_t` variables before the division — matching the vec.c pattern that correctly generates unsigned `div`. (`src/strbuf.c`) |

After both fixes all 1478 tests passed at C0, C1, and C2.

## Issues found during stage 96 self-hosting test

None. The `parser_free`/`codegen_free`/`reset_error_state` lifecycle additions
and the `owned_strings` Vec in `CodeGen` produced no bootstrap failures.
The `codegen_free` loop over `owned_strings` uses the two-statement
`char **pp = ...; char *s = *pp;` split pattern (avoiding the
`*(T **)vec_get(...)` form C0 cannot parse) as prescribed by the spec's
bootstrap caveat, and passed C0 compilation without incident.
All 1483 tests passed at C0, C1, and C2.

## Issues found during stage 97 self-hosting test

None. The designated-initializer implementation (parser, codegen for local/global structs and arrays) compiled cleanly under C0. All new codegen code uses fixed-size arrays (`MAX_STRUCT_FIELDS_DESIGNATED = 64`, `MAX_ARRAY_ELEMS_DESIGNATED = 1024`) rather than VLAs to maintain self-hosting compatibility. All 1501 tests passed at C0, C1, and C2.

## Issues found during stage 106 self-hosting test

None. The `restrict` keyword changes (TOKEN_RESTRICT in lexer/parser) and the
stub header additions are pure C-source-visible changes — the compiler's own
source code does not use `restrict`, and the new header declarations add no
code to the compiler binary. The `long long` return-value bug fix (adding
TYPE_LONG_LONG/TYPE_UNSIGNED_LONG_LONG to rhs_is_long checks in six codegen
sites) produces no behavioural change on the compiler's own source because the
compiler's internal functions do not return `long long`. All 1607 tests passed
at C0, C1, and C2 with no source changes needed during the bootstrap.

## Result (stage 106)

**Date:** 2026-06-12

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.01060000.00848` | `GNU_13_3_0` | 1607/1607 |
| C1 | `build/ccompiler-c1` | `00.02.01060000.00849` | `ClaudeC99_v00_02_01060000_00848` | 1607/1607 |
| C2 | `build/ccompiler-c2` | `00.02.01060000.00850` | `ClaudeC99_v00_02_01060000_00849` | 1607/1607 |

## Issues found during stage 107 self-hosting test

None. The `inline` keyword changes (TOKEN_INLINE in lexer/parser),
`test/include/assert.h`, the `va_copy` codegen fix, and the `__FILE__`/`__LINE__`
expansion fix in `expand_macros_text` are all C-source-visible changes that the
compiler's own source code does not exercise. The new static globals
(`g_expand_source_path`, `g_expand_current_line`) in `preprocessor.c` are
straightforward additions with no interaction with the existing bootstrap path.
All 1615 tests passed at C0, C1, and C2 with no source changes needed during
the bootstrap.

## Result (stage 107)

**Date:** 2026-06-13

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.01070000.00855` | `GNU_13_3_0` | 1615/1615 |
| C1 | `build/ccompiler-c1` | `00.02.01070000.00856` | `ClaudeC99_v00_02_01070000_00855` | 1615/1615 |
| C2 | `build/ccompiler-c2` | `00.02.01070000.00857` | `ClaudeC99_v00_02_01070000_00856` | 1615/1615 |

## Issues found during stage 108 self-hosting test

None. The `#elifdef`/`#elifndef` additions are confined to `src/preprocessor.c`
and `src/version.c`. The compiler's own source code does not use either directive;
the new branches are reached only if the preprocessor encounters those keywords,
so there is no code path change during bootstrap. All 1621 tests passed at C0,
C1, and C2 with no source changes needed during the bootstrap.

## Result (stage 108)

**Date:** 2026-06-13

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.01080000.00860` | `GNU_13_3_0` | 1621/1621 |
| C1 | `build/ccompiler-c1` | `00.02.01080000.00861` | `ClaudeC99_v00_02_01080000_00860` | 1621/1621 |
| C2 | `build/ccompiler-c2` | `00.02.01080000.00862` | `ClaudeC99_v00_02_01080000_00861` | 1621/1621 |

## Issues found during stage 112 self-hosting test

Two bootstrap failures were surfaced and fixed.

| # | Symptom | Root cause | Fix |
|---|---------|------------|-----|
| 1 | C1 bootstrap of `src/codegen.c` failed: `error: expected ']', got '+'` | New local array declarations used `[MAX_CALL_LAYOUT_ITEMS + 2]` as the dimension. ClaudeC99 does not support arithmetic expressions as local array dimension sizes (only single-identifier macros or literals). | Changed all three `[MAX_CALL_LAYOUT_ITEMS + 2]` declarations to the literal `[26]` (= 24 + 2). |
| 2 | `test_fp_varargs__0` segfault: `movaps` general-protection fault | The variadic register-save area was allocated as 184 bytes; the xmm0 slot was computed at `[rbp - 184 + 48] = [rbp - 136]`. With `rbp mod 16 = 0` (true for all functions: `call` + `push rbp` = 16 bytes, restoring alignment), `[rbp - 136] mod 16 = 8`, which is not 16-byte aligned as `movaps` requires. | Changed the save-area allocation from 184 to 176 bytes. With rso = 176, xmm0 slot at `[rbp - 128]` has `128 mod 16 = 0`. The total frame size is still rounded to 16 bytes by the existing `(stack_size + 15) & ~15` rounding. |
| 3 | `printf("%.0f\n", d)` printed `0` instead of `42` | `compute_call_layout` used `call_node->children[i]->decl_type` to classify variadic extra args. For `AST_VAR_REF` expression nodes, `decl_type` is 0 (TYPE_VOID), so the double was classified as a GP arg instead of XMM. | `compute_call_layout` now accepts a `const TypeKind *actual_types` array; the call site computes `actual_types[i] = expr_result_type(cg, node->children[i])` before calling `compute_call_layout`, providing correct types for all args including variadic extras. |

After all three fixes, 1650/1650 tests passed at C0, C1, and C2 with no further changes needed.

## Result (stage 112)

**Date:** 2026-06-13

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.01120000.00889` | `GNU_13_3_0` | 1650/1650 |
| C1 | `build/ccompiler-c1` | `00.02.01120000.00890` | `ClaudeC99_v00_02_01120000_00889` | 1650/1650 |
| C2 | `build/ccompiler-c2` | `00.02.01120000.00891` | `ClaudeC99_v00_02_01120000_00890` | 1650/1650 |

## Issues found during stage 114 self-hosting test

None. The new codegen paths (FP array subscript read/write, nested brace local
array initialization, mixed FP/int ternary normalization, string literal
subscript, global nested-brace array initialization) all involve data types and
patterns that the compiler's own source code does not exercise: no `float` or
`double` arrays, no nested-brace multidimensional initializers, no FP branches
in ternary expressions, and no string-literal subscripting. The `emit_local_array_init`
and `emit_global_array_elements` helper additions are pure additions with no
interaction with existing bootstrap paths. The parser change (allowing
`AST_STRING_LITERAL` as subscript base) is only triggered by string literals
used as subscript targets, which the compiler source never does.
All 1841 tests passed at C0, C1, and C2 with no source changes needed during
the bootstrap.

## Issues found during stage 115 self-hosting test

None. The change replaces four literal-only array dimension reads in
`src/parser.c` with calls to `eval_const_expr()`. The compiler's own source
code uses only plain integer literals as array dimensions (e.g.
`int dims[MAX_ARRAY_DIMS]`) — never a macro arithmetic expression — so all
four sites take exactly the same code path before and after this change during
bootstrap. All 1850 tests passed at C0, C1, and C2 with no source changes
needed during the bootstrap.

## Issues found during stage 117 self-hosting test

None. The compiler's own source does not use struct members of type `double`
or `float` in arithmetic expressions — all FP computation uses local `double`
variables, not struct fields. The bootstrap produced identical output to the
pre-fix compiler for all three passes. All 1863 tests passed at C0, C1, and C2
with no source changes needed during bootstrap.

## Result (stage 117)

**Date:** 2026-06-14

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.01170000.00918` | `gcc_Ubuntu_13_3_0` | 1863/1863 |
| C1 | `build/ccompiler-c1` | `00.02.01170000.00919` | `ClaudeC99_v00_02_01170000_00918` | 1863/1863 |
| C2 | `build/ccompiler-c2` | `00.02.01170000.00920` | `ClaudeC99_v00_02_01170000_00919` | 1863/1863 |

## Issues found during stage 122 self-hosting test

None. Stage 122 changes the prologue and epilogue of every generated function,
but C0 (GCC-built) already applies this change when compiling the stage-122 source.
The print_asm expected files were regenerated from the GCC-built compiler before the
self-host run, so all 21 print_asm tests pass at C0. C1 and C2 both generate the
same `mov [rbp - 8], rbx` / `mov rbx, [rbp - 8]` instructions and the same
shifted local-variable offsets as C0, confirming the bootstrap reached a stable
fixed point. All 1894 tests passed at C0, C1, and C2 with no source changes needed.

## Result (stage 122)

**Date:** 2026-06-14

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.01220000.00953` | `gcc_Ubuntu_13_3_0` | 1894/1894 |
| C1 | `build/ccompiler-c1` | `00.02.01220000.00954` | `ClaudeC99_v00_02_01220000_00953` | 1894/1894 |
| C2 | `build/ccompiler-c2` | `00.02.01220000.00955` | `ClaudeC99_v00_02_01220000_00954` | 1894/1894 |

## Issues found during stage 123 self-hosting test

Stage 123 (five ABI/codegen bug fixes from CC99_FIX_REPORT-02) did not include
a self-hosting test during its implementation session. A latent bootstrap
incompatibility introduced in that stage was discovered and fixed during stage
124 (see below).

## Issues found during stage 124 self-hosting test

One bootstrap failure was surfaced and fixed.

| # | Symptom | Root cause | Fix |
|---|---------|------------|-----|
| 1 | C0→C1 bootstrap of `src/codegen.c` failed: `error: expected ';', got ',' (',')` at line 4085 | Stage 123 introduced `int sp_is_xmm[26], sp_reg[26], sp_is_float[26], nsp = 0;` — a single declaration with multiple declarators where some include array-dimension brackets. ClaudeC99's parser handles multi-declarator scalar declarations but does not support array-dimension syntax in any but the first declarator. | Split the single declaration into four separate `int` declarations (`src/codegen.c`). |

After the fix, all 1912 tests passed at C0, C1, and C2 with no further changes needed.

## Result (stage 124)

**Date:** 2026-06-14

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.01240000.00964` | `gcc_Ubuntu_13_3_0` | 1912/1912 |
| C1 | `build/ccompiler-c1` | `00.02.01240000.00965` | `ClaudeC99_v00_02_01240000_00964` | 1912/1912 |
| C2 | `build/ccompiler-c2` | `00.02.01240000.00966` | `ClaudeC99_v00_02_01240000_00965` | 1912/1912 |

## Issues found during stage 121 self-hosting test

None. The compiler's own source uses `switch` extensively on `int`-typed
discriminants (TypeKind enums, token types, AST node types, etc.). None of
the existing switches use a `long`, `long long`, or `unsigned long long`
discriminant, so `disc_is_64` is 0 for every switch during C0→C1→C2 bootstrap
and the new 64-bit branch is never taken. Bootstrap produced identical output
at C0, C1, and C2. All 1892 tests passed with no source changes needed.

## Result (stage 121)

**Date:** 2026-06-14

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.01210000.00946` | `GNU_13_3_0` | 1892/1892 |
| C1 | `build/ccompiler-c1` | `00.02.01210000.00947` | `ClaudeC99_v00_02_01210000_00946` | 1892/1892 |
| C2 | `build/ccompiler-c2` | `00.02.01210000.00948` | `ClaudeC99_v00_02_01210000_00947` | 1892/1892 |

## Issues found during stage 120 self-hosting test

None. The compiler's own source does not use `++`/`--` on float or double
struct members — all FP increment patterns in the compiler source use scalar
local variables, not struct fields. The new FP early-return path in
`codegen_inc_dec_general` is never triggered during a self-host build.
Bootstrap produced identical output at C0, C1, and C2. All 1886 tests passed
with no source changes needed during bootstrap.

## Result (stage 120)

**Date:** 2026-06-14

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.01200000.00940` | `GNU_13_3_0` | 1886/1886 |
| C1 | `build/ccompiler-c1` | `00.02.01200000.00941` | `ClaudeC99_v00_02_01200000_00940` | 1886/1886 |
| C2 | `build/ccompiler-c2` | `00.02.01200000.00942` | `ClaudeC99_v00_02_01200000_00941` | 1886/1886 |

## Issues found during stage 119 self-hosting test

None. The compiler's own source does not use file-scope struct variables with
FP fields in arithmetic expressions — all floating-point computation is done
via local `double` variables, not fields of global structs. The five
global-fallback patches to `expr_result_type()` and `sizeof_type_of_expr()`,
and the global-pointer fallback in `emit_arrow_addr()`, all extend code paths
that are never taken during a self-host build. Bootstrap produced identical
output at C0, C1, and C2. All 1879 tests passed with no source changes needed.

## Result (stage 119)

**Date:** 2026-06-14

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.01190000.00932` | `GNU_13_3_0` | 1879/1879 |
| C1 | `build/ccompiler-c1` | `00.02.01190000.00933` | `ClaudeC99_v00_02_01190000_00932` | 1879/1879 |
| C2 | `build/ccompiler-c2` | `00.02.01190000.00934` | `ClaudeC99_v00_02_01190000_00933` | 1879/1879 |

## Issues found during stage 118 self-hosting test

None. The compiler's own source uses pointer relational comparisons in several
places (e.g. `p < end`-style loops in string-processing helpers and `vec_get`
bounds checks). These expressions are now routed through the new `is_pointer_cmp`
path and emit unsigned `setb`/`setbe`/`seta`/`setae` variants instead of the
signed variants. The generated code is functionally equivalent because heap and
stack addresses always have the high bit clear on x86-64 Linux, and the self-host
run confirmed correctness: C1 and C2 produced identical test output to C0 on all
1872 tests. No source changes needed during bootstrap.

## Result (stage 118)

**Date:** 2026-06-14

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.01180000.00926` | `gcc_Ubuntu_13_3_0` | 1872/1872 |
| C1 | `build/ccompiler-c1` | `00.02.01180000.00927` | `ClaudeC99_v00_02_01180000_00926` | 1872/1872 |
| C2 | `build/ccompiler-c2` | `00.02.01180000.00928` | `ClaudeC99_v00_02_01180000_00927` | 1872/1872 |

## Issues found during stage 116 self-hosting test

None. Bug 1 (BSS struct array size) and Bug 2 (char[N] string-literal inline
bytes) do not appear in the compiler's own source: the compiler uses no
file-scope uninitialized struct arrays (struct data lives in heap-allocated
types, not BSS), and uses `char *` pointer members rather than `char[N]`
embedded arrays. All 1857 tests passed at C0, C1, and C2 with no source
changes needed during bootstrap.

## Result (stage 116)

**Date:** 2026-06-14

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.01160000.00912` | `GNU_13_3_0` | 1857/1857 |
| C1 | `build/ccompiler-c1` | `00.02.01160000.00913` | `ClaudeC99_v00_02_01160000_00912` | 1857/1857 |
| C2 | `build/ccompiler-c2` | `00.02.01160000.00914` | `ClaudeC99_v00_02_01160000_00913` | 1857/1857 |

## Result (stage 115)

**Date:** 2026-06-13

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.01150000.00906` | `GNU_13_3_0` | 1850/1850 |
| C1 | `build/ccompiler-c1` | `00.02.01150000.00907` | `ClaudeC99_v00_02_01150000_00906` | 1850/1850 |
| C2 | `build/ccompiler-c2` | `00.02.01150000.00908` | `ClaudeC99_v00_02_01150000_00907` | 1850/1850 |

## Result (stage 114)

**Date:** 2026-06-13

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.01140000.00899` | `GNU_13_3_0` | 1841/1841 |
| C1 | `build/ccompiler-c1` | `00.02.01140000.00900` | `ClaudeC99_v00_02_01140000_00899` | 1841/1841 |
| C2 | `build/ccompiler-c2` | `00.02.01140000.00901` | `ClaudeC99_v00_02_01140000_00900` | 1841/1841 |

## Issues found during stage 111 self-hosting test

None. The FP comparison and boolean-context additions (`emit_fp_bool_to_rax`,
`emit_cond_cmp_zero` FP branch, FP comparison block in `AST_BINARY_OP`, FP
logical NOT in unary `!`, FP condition in `AST_CONDITIONAL_EXPR`) all involve
code paths that the compiler's own source code does not exercise: the compiler
source uses no `float` or `double` comparisons, no FP boolean conditions, and
no FP logical NOT. The new SSE2 comparison instructions (`ucomiss`/`ucomisd`)
are only emitted when a comparison operator is applied to a float/double operand,
which never occurs during a self-host build.
All 1643 tests passed at C0, C1, and C2 with no source changes needed.

## Result (stage 111)

**Date:** 2026-06-13

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.01110000.00881` | `GNU_13_3_0` | 1643/1643 |
| C1 | `build/ccompiler-c1` | `00.02.01110000.00882` | `ClaudeC99_v00_02_01110000_00881` | 1643/1643 |
| C2 | `build/ccompiler-c2` | `00.02.01110000.00883` | `ClaudeC99_v00_02_01110000_00882` | 1643/1643 |

## Issues found during stage 110 self-hosting test

None. The FP arithmetic additions (SSE2 binary arithmetic, UAC, unary minus,
casts, implicit int→FP coercion) all involve code paths that the compiler's
own source code does not exercise: the compiler source uses no `float` or
`double` arithmetic, no FP unary minus, and no FP casts. The two new CodeGen
fields (`fp_sign_mask_f32_emitted`, `fp_sign_mask_f64_emitted`) are initialized
to 0 and never set during a self-host build; the updated `codegen_emit_fp_literals`
emits the sign-mask entries only when these flags are non-zero. The extended
`emit_fp_widen_if_needed` and `emit_convert` FP branches are only entered when
an FP type is encountered, which the compiler source never produces.
All 1635 tests passed at C0, C1, and C2 with no source changes needed.

## Result (stage 110)

**Date:** 2026-06-13

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.01100000.00872` | `GNU_13_3_0` | 1635/1635 |
| C1 | `build/ccompiler-c1` | `00.02.01100000.00873` | `ClaudeC99_v00_02_01100000_00872` | 1635/1635 |
| C2 | `build/ccompiler-c2` | `00.02.01100000.00874` | `ClaudeC99_v00_02_01100000_00873` | 1635/1635 |

## Issues found during stage 109 self-hosting test

None. The `float`/`double` type additions (new token kinds, AST node, type
singletons, lexer FP literal scanning, parser type-specifier and primary
expression paths, codegen FP literal pool, and load/store helpers) all involve
code paths that the compiler's own source does not exercise: the compiler source
uses no `float` or `double` types or literals. The `FpLiteral` Vec added to
`CodeGen`, the `fp_literals` field in `codegen_init`/`codegen_free`, and the new
`codegen_emit_fp_literals` emission function are all inert during a self-host
build. All 1627 tests passed at C0, C1, and C2 with no source changes needed
during the bootstrap.

## Result (stage 109)

**Date:** 2026-06-13

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.01090000.00867` | `GNU_13_3_0` | 1627/1627 |
| C1 | `build/ccompiler-c1` | `00.02.01090000.00868` | `ClaudeC99_v00_02_01090000_00867` | 1627/1627 |
| C2 | `build/ccompiler-c2` | `00.02.01090000.00869` | `ClaudeC99_v00_02_01090000_00868` | 1627/1627 |

## Issues found during stage 104 self-hosting test

None. The new constant-expression evaluator functions (`eval_const_relational`,
`eval_const_equality`, `eval_const_logical_and`, `eval_const_logical_or`,
`eval_const_conditional`) are purely token-stream recursive arithmetic with no dynamic
allocation and no new AST node types. The `eval_const_init` additions (`<`, `<=`, `>`,
`>=`, `==`, `!=`, `&&`, `||`, `AST_CONDITIONAL_EXPR`) are pure integer comparisons on
values already evaluated. The compiler's own constant expressions (case labels, enum
values, block-scope statics) use none of the new operators, so no compiler source changes
were needed. The additive/shift precedence fix does not change evaluated values in the
compiler's own source (no existing use mixes `+`/`-` with `<<`/`>>` without parentheses).
All 1584 tests passed at C0, C1, and C2.

## Result (stage 104)

**Date:** 2026-06-11

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.01040000.00837` | `GNU_13_3_0` | 1584/1584 |
| C1 | `build/ccompiler-c1` | `00.02.01040000.00838` | `ClaudeC99_v00_02_01040000_00837` | 1584/1584 |
| C2 | `build/ccompiler-c2` | `00.02.01040000.00839` | `ClaudeC99_v00_02_01040000_00838` | 1584/1584 |

## Issues found during stage 103 self-hosting test

None. The new `eval_const_init` helper is purely recursive arithmetic with no dynamic
allocation and no new AST node types. The compiler's own source uses block-scope `static`
scalars exclusively with simple literals (0, 1, -1, NULL), all of which go through the
`AST_INT_LITERAL` branch — identical behavior to the old code. All 1569 tests passed at
C0, C1, and C2.

## Result (stage 103)

**Date:** 2026-06-11

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.01030000.00831` | `GNU_13_3_0` | 1569/1569 |
| C1 | `build/ccompiler-c1` | `00.02.01030000.00832` | `ClaudeC99_v00_02_01030000_00831` | 1569/1569 |
| C2 | `build/ccompiler-c2` | `00.02.01030000.00833` | `ClaudeC99_v00_02_01030000_00832` | 1569/1569 |

## Issues found during stage 102 self-hosting test

None. The new designated-init handling, struct/union slot emission, and
2D row emission in `codegen_emit_local_statics` all use patterns already
verified in the global array path. The multidimensional `.bss` fixes use
only `sv->full_type->size` (an existing field) and `resb` (already used
for struct/union bss). The compiler's own source uses no block-scope
static arrays of structs, unions, or multiple dimensions, so no compiler
source changes were needed. All 1560 tests passed at C0, C1, and C2.

## Result (stage 102)

**Date:** 2026-06-11

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.01020000.00824` | `GNU_13_3_0` | 1560/1560 |
| C1 | `build/ccompiler-c1` | `00.02.01020000.00825` | `ClaudeC99_v00_02_01020000_00824` | 1560/1560 |
| C2 | `build/ccompiler-c2` | `00.02.01020000.00826` | `ClaudeC99_v00_02_01020000_00825` | 1560/1560 |

## Issues found during stage 101 self-hosting test

None. The new array/struct/union static-local registration paths use
`vec_push` (the established pattern), and `codegen_emit_local_statics`
uses fixed-size `slots[]` arrays bounded by `MAX_ARRAY_ELEMS_DESIGNATED`
(already present for the global array path). The compiler's own source
uses block-scope `static` scalars and pointers extensively but no
`static` array or struct locals, so the bootstrap cycle required no
source changes. All 1552 tests passed at C0, C1, and C2.

## Result (stage 101)

**Date:** 2026-06-10

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.01010000.00819` | `GNU_13_3_0` | 1552/1552 |
| C1 | `build/ccompiler-c1` | `00.02.01010000.00820` | `ClaudeC99_v00_02_01010000_00819` | 1552/1552 |
| C2 | `build/ccompiler-c2` | `00.02.01010000.00821` | `ClaudeC99_v00_02_01010000_00820` | 1552/1552 |

## Issues found during stage 100 self-hosting test

None. The `eval_const_primary` sizeof extension and the `parse_external_declaration` path replacements are purely parser-level changes with no new AST node types, no dynamic allocation, and no codegen changes. All new code uses the existing `parse_type_name` / `type_size` / `lexer_store_bytes` helpers already verified self-hosting. The `sizeof(void *)` fix in `parse_primary` uses `parse_type_name` followed by a `t->kind == TYPE_VOID` check — the same pattern used for array incomplete-type detection. All 1544 tests passed at C0, C1, and C2.

## Result (stage 100)

**Date:** 2026-06-10

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.01000000.00812` | `GNU_13_3_0` | 1544/1544 |
| C1 | `build/ccompiler-c1` | `00.02.01000000.00813` | `ClaudeC99_v00_02_01000000_00812` | 1544/1544 |
| C2 | `build/ccompiler-c2` | `00.02.01000000.00814` | `ClaudeC99_v00_02_01000000_00813` | 1544/1544 |

## Issues found during stage 99 self-hosting test

None. The extended `eval_const_expr` evaluator is purely recursive arithmetic with no dynamic allocation and no new AST nodes, so it compiled cleanly under C0. The forward-declaration enum tag path uses `vec_push` exactly as existing struct/union tag paths do. All 1531 tests passed at C0, C1, and C2.

## Result (stage 99)

**Date:** 2026-06-10

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.00990000.00805` | `GNU_13_3_0` | 1531/1531 |
| C1 | `build/ccompiler-c1` | `00.02.00990000.00806` | `ClaudeC99_v00_02_00990000_00805` | 1531/1531 |
| C2 | `build/ccompiler-c2` | `00.02.00990000.00807` | `ClaudeC99_v00_02_00990000_00806` | 1531/1531 |

## Issues found during stage 98 self-hosting test

None. The compound literal implementation compiled cleanly under C0. The compound literal stack-offset pre-scan and codegen use the standard `for`-over-children pattern (no fixed-size temp arrays, no VLAs). The `parse_postfix` compound literal detection uses an `int saved_pos`/`Token saved_token` checkpoint to restore the lexer when `(type-name)` is not followed by `{`. All 1521 tests passed at C0, C1, and C2.

## Result (stage 98)

**Date:** 2026-06-10

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.00980000.00799` | `GNU_13_3_0` | 1521/1521 |
| C1 | `build/ccompiler-c1` | `00.02.00980000.00800` | `ClaudeC99_v00_02_00980000_00799` | 1521/1521 |
| C2 | `build/ccompiler-c2` | `00.02.00980000.00801` | `ClaudeC99_v00_02_00980000_00800` | 1521/1521 |

## Result (stage 97)

**Date:** 2026-06-10

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.00970000.00792` | `GNU_13_3_0` | 1501/1501 |
| C1 | `build/ccompiler-c1` | `00.02.00970000.00793` | `ClaudeC99_v00_02_00970000_00792` | 1501/1501 |
| C2 | `build/ccompiler-c2` | `00.02.00970000.00794` | `ClaudeC99_v00_02_00970000_00793` | 1501/1501 |

## Result (stage 96)

**Date:** 2026-06-08

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.00960000.00786` | `GNU_13_3_0` | 1483/1483 |
| C1 | `build/ccompiler-c1` | `00.02.00960000.00787` | `ClaudeC99_v00_02_00960000_00786` | 1483/1483 |
| C2 | `build/ccompiler-c2` | `00.02.00960000.00788` | `ClaudeC99_v00_02_00960000_00787` | 1483/1483 |

## Issues found during stage 95-12 self-hosting test

None. The preprocessor `eval_cond_unary` StrBuf conversion and the `SwitchCtx`
dynamic label-table conversion produced no bootstrap failures. The new
`(SwitchLabel *)vec_get(...)` accesses use the cast-of-pointer form (then `->`),
not the `*(T **)expr` cast-of-deref pattern C0 cannot parse, so no split was
needed. A dangling-pointer bug in the switch lifecycle (the post-body
`vec_free(&ctx->entries)` reused a `ctx` pointer invalidated when nested
switches reallocated `switch_stack`) was caught by the existing
`test_switch_nested_20_deep` test during the GCC test run and fixed before the
bootstrap by re-fetching the live top element via `vec_get`. All 1481 tests
passed at C0, C1, and C2.

## Result (stage 95-12)

**Date:** 2026-06-08

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.00951200.00778` | `GNU_13_3_0` | 1481/1481 |
| C1 | `build/ccompiler-c1` | `00.02.00951200.00779` | `ClaudeC99_v00_02_00951200_00778` | 1481/1481 |
| C2 | `build/ccompiler-c2` | `00.02.00951200.00780` | `ClaudeC99_v00_02_00951200_00779` | 1481/1481 |

## Issues found during stage 95-11 self-hosting test

None. The codegen struct `const char *` pointer migrations and `user_labels` Vec
conversion produced no bootstrap failures. All 1479 tests passed at C0, C1, and C2.

## Result (stage 95-11)

**Date:** 2026-06-08

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.00951100.00767` | `GNU_13_3_0` | 1479/1479 |
| C1 | `build/ccompiler-c1` | `00.02.00951100.00768` | `ClaudeC99_v00_02_00951100_00767` | 1479/1479 |
| C2 | `build/ccompiler-c2` | `00.02.00951100.00769` | `ClaudeC99_v00_02_00951100_00768` | 1479/1479 |

## Issues found during stage 95-10 self-hosting test

None. The parser.h `const char *` pointer migration produced no bootstrap failures.
All 1479 tests passed at C0, C1, and C2.

## Result (stage 95-10)

**Date:** 2026-06-07

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.00951000.00756` | `GNU_13_3_0` | 1479/1479 |
| C1 | `build/ccompiler-c1` | `00.02.00951000.00757` | `ClaudeC99_v00_02_00951000_00756` | 1479/1479 |
| C2 | `build/ccompiler-c2` | `00.02.00951000.00758` | `ClaudeC99_v00_02_00951000_00757` | 1479/1479 |

## Issues found during stage 95-09 self-hosting test

None. The `ASTNode.value` pointer migration produced no bootstrap failures.
All 1479 tests passed at C0, C1, and C2.

## Result (stage 95-09)

**Date:** 2026-06-07

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.00950900.00741` | `gcc_Ubuntu_13_3_0` | 1479/1479 |
| C1 | `build/ccompiler-c1` | `00.02.00950900.00742` | `ClaudeC99_v00_02_00950900_00741` | 1479/1479 |
| C2 | `build/ccompiler-c2` | `00.02.00950900.00743` | `ClaudeC99_v00_02_00950900_00742` | 1479/1479 |

C0, C1, and C2 each compile successfully with distinct version strings and
full build provenance. The compiler is self-hosting and the bootstrap is
reproducible.

## Result (stage 95-08)

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.00950800.00731` | `gcc_Ubuntu_13_3_0` | 1478/1478 |
| C1 | `build/ccompiler-c1` | `00.02.00950800.00732` | `ClaudeC99_v00_02_00950800_00731` | 1478/1478 |
| C2 | `build/ccompiler-c2` | `00.02.00950800.00733` | `ClaudeC99_v00_02_00950800_00732` | 1478/1478 |

C0, C1, and C2 each compile successfully with distinct version strings and
full build provenance. The compiler is self-hosting and the bootstrap is
reproducible.

## Issues found during stage 95-07 self-hosting test

None. The `MAX_SWITCH_DEPTH` Vec conversion and `MAX_CALL_LAYOUT_ITEMS` bounds check
produced no bootstrap failures. The pattern used — local `SwitchCtx` variable + `vec_push`
+ single-star `vec_get` cast — is well within what C0 can parse. All 1471 tests passed
at each stage.

## Result (stage 95-07)

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.00950700.00718` | `GNU_13_3_0` | 1471/1471 |
| C1 | `build/ccompiler-c1` | `00.02.00950700.00719` | `ClaudeC99_v00_02_00950700_00718` | 1471/1471 |
| C2 | `build/ccompiler-c2` | `00.02.00950700.00720` | `ClaudeC99_v00_02_00950700_00719` | 1471/1471 |

C0, C1, and C2 each compile successfully with distinct version strings and
full build provenance. The compiler is self-hosting and the bootstrap is
reproducible.

## Issues found during stage 95-06 self-hosting test

None. All four Vec conversions (PARSER_MAX_STRUCT_FIELDS, MAX_BREAK_DEPTH,
PARSER_MAX_TYPEDEFS, PARSER_MAX_FUNCTIONS) produced no bootstrap failures.
The C0 bootstrap patterns used (local BreakFrame/FuncSig/TypedefEntry/StructField
variables with vec_push, and single-star vec_get casts) are well within what C0
can parse. All 1471 tests passed at each stage.

## Result (stage 95-06)

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.00950600.00711` | `GNU_13_3_0` | 1471/1471 |
| C1 | `build/ccompiler-c1` | `00.02.00950600.00712` | `ClaudeC99_v00_02_00950600_00711` | 1471/1471 |
| C2 | `build/ccompiler-c2` | `00.02.00950600.00713` | `ClaudeC99_v00_02_00950600_00712` | 1471/1471 |

C0, C1, and C2 each compile successfully with distinct version strings and
full build provenance. The compiler is self-hosting and the bootstrap is
reproducible.

## Issues found during stage 95-05 self-hosting test

Two latent bugs were surfaced and fixed during this bootstrap run.

| # | Symptom | Root cause | Fix |
|---|---------|------------|-----|
| 1 | C0→C1 bootstrap compilation of `src/codegen.c` failed: `error: expected expression, got ')'` at a bogus line number | The pattern `*(ASTNode **)vec_get(...)` causes a parse error in C0. When `parse_unary` consumes the outer `*`, the inner `parse_primary` sees `(` and consumes it, calling `parse_expression` with `ASTNode` as the current token. Since `ASTNode` is a typedef-name (not starting `(`), `parse_cast` cannot recognize the cast and `parse_expression` treats `ASTNode * *` as a multiplication followed by a dereference-of-`)`, yielding "expected expression, got ')'". (The bogus line number is a known lexer-position drift in the save/restore paths of `parse_cast` and `parse_assignment_expression`.) | Split `*(ASTNode **)vec_get(...)` into two statements: `ASTNode **s_ptr = (ASTNode **)vec_get(...); ASTNode *s = *s_ptr;` (`src/codegen.c`) |
| 2 | C1 crashed with `vec_push: capacity overflow` when compiling functions with ≥ 9 parameters | `vec_push` checked `v->cap > (size_t)-1 / 2` to detect capacity near overflow before doubling. Our compiler emits `cqo; idiv` (signed division) for this expression because the `is_unsigned` flag is not propagated through cast expressions (`AST_CAST` codegen sets `result_type` but not `is_unsigned`). Signed division of `-1 / 2 = 0`, so any non-zero `cap` value triggered the false overflow. The identical bug was fixed in `vec_reserve` during stage 95-04. | Copy `v->cap` and `(size_t)-1` to local `size_t` variables before the comparison and doubling — local `size_t` declarations correctly generate unsigned division. (`src/vec.c`) |

After both fixes all 1471 tests passed at C0, C1, and C2.

## Result (stage 95-05)

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.00950500.00698` | `GNU_13_3_0` | 1471/1471 |
| C1 | `build/ccompiler-c1` | `00.02.00950500.00699` | `ClaudeC99_v00_02_00950500_00698` | 1471/1471 |
| C2 | `build/ccompiler-c2` | `00.02.00950500.00700` | `ClaudeC99_v00_02_00950500_00699` | 1471/1471 |

C0, C1, and C2 each compile successfully with distinct version strings and
full build provenance. The compiler is self-hosting and the bootstrap is
reproducible.

## Issues found during stage 95-04 self-hosting test

Two issues were discovered and fixed during this bootstrap run. Both are
pre-existing latent defects that stage 95-04 was the first to exercise.

| # | Symptom | Root cause | Fix |
|---|---------|------------|-----|
| 1 | Link error `undefined reference to 'vec_init'`, `vec_push`, `vec_get` for C1 | `src/vec.c` and `src/strbuf.c` were missing from `SRC_FILES` in `build.sh` since stage 95-02 when they were added; the normal cmake build picked them up via `CMakeLists.txt`, but the bootstrap script's hand-maintained list was not updated. | Added `src/strbuf.c` and `src/vec.c` to `SRC_FILES` in `build.sh`. |
| 2 | C1 crash: `internal error: vec_reserve: capacity overflow` on union/enum/local-static tests | `vec_reserve` contains `(size_t)-1 / v->elem_size`; our compiler emits `cqo; idiv` (signed division) for this expression because `v->elem_size` is a struct member accessed through a pointer and the unsigned type is not correctly propagated to the division codegen. The signed quotient of `(unsigned long)-1 / 264` ≈ `0`, so `min_cap (8) > 0` triggered the fatal error. | Rewrote the overflow check in `vec_reserve` to copy struct members to explicit local `size_t` variables first — local `size_t` variables correctly generate `div`. |

After both fixes all 1471 tests passed at C0, C1, and C2.

## Result (stage 95-04)

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.00950400.00683` | `GNU_13_3_0` | 1471/1471 |
| C1 | `build/ccompiler-c1` | `00.02.00950400.00684` | `ClaudeC99_v00_02_00950400_00683` | 1471/1471 |
| C2 | `build/ccompiler-c2` | `00.02.00950400.00685` | `ClaudeC99_v00_02_00950400_00684` | 1471/1471 |

C0, C1, and C2 each compile successfully with distinct version strings and
full build provenance. The compiler is self-hosting and the bootstrap is
reproducible.

## Issues found during stage 95-03 self-hosting test

None. `strbuf.c` is not compiled by the self-hosted compiler (it is only a
utility library consumed by future growable-storage stages). The unit tests are
compiled by the system GCC and do not participate in the C1/C2 bootstrap.
All 1471 tests passed at each stage.

## Result (stage 95-03)

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.00950300.00672` | `GNU_13_3_0` | 1471/1471 |
| C1 | `build/ccompiler-c1` | `00.02.00950300.00673` | `ClaudeC99_v00_02_00950300_00672` | 1471/1471 |
| C2 | `build/ccompiler-c2` | `00.02.00950300.00674` | `ClaudeC99_v00_02_00950300_00673` | 1471/1471 |

C0, C1, and C2 each compile successfully with distinct version strings and
full build provenance. The compiler is self-hosting and the bootstrap is
reproducible.

## Issues found during stage 95-02 self-hosting test

None. `vec.c` is not compiled by the self-hosted compiler (it is only a utility
library consumed by future growable-storage stages). The new `test/unit/`
suite is compiled by the system GCC in the unit test runner and does not
participate in the C1/C2 bootstrap. All 1412 tests passed at each stage.

## Result (stage 95-02)

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.00950200.00665` | `GNU_13_3_0` | 1412/1412 |
| C1 | `build/ccompiler-c1` | `00.02.00950200.00666` | `ClaudeC99_v00_02_00950200_00665` | 1412/1412 |
| C2 | `build/ccompiler-c2` | `00.02.00950200.00667` | `ClaudeC99_v00_02_00950200_00666` | 1412/1412 |

C0, C1, and C2 each compile successfully with distinct version strings and
full build provenance. The compiler is self-hosting and the bootstrap is
reproducible. Timeout guards (300 s per file) added in stage 93 were confirmed
active — all modules compiled well within the limit.

## Result (stage 94)

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.00940000.00657` | `GNU_13_3_0` | 1306/1306 |
| C1 | `build/ccompiler-c1` | `00.02.00940000.00658` | `ClaudeC99_v00_02_00940000_00657` | 1306/1306 |
| C2 | `build/ccompiler-c2` | `00.02.00940000.00659` | `ClaudeC99_v00_02_00940000_00658` | 1306/1306 |

C0, C1, and C2 each compile successfully with distinct version strings and
full build provenance: C1's BuiltBy names C0's exact version, and C2's BuiltBy
names C1's exact version. The compiler is self-hosting and the bootstrap is
reproducible. Timeout guards (300 s per file) added in stage 93 were confirmed
active — all modules compiled well within the limit.

## Issues found during stage 125 self-hosting test

None. The new FP-global-from-integer-initializer path in `codegen_add_global`
is triggered only when a file-scope `float` or `double` variable is initialized
from an integer literal — the compiler's own source has no such declarations
(all global FP data in the compiler uses explicit floating-point literals or is
uninitialized). The variadic float→double promotion (`cvtss2sd` in the
`involves_special` call path) is triggered only for `float`-typed arguments in
variadic calls — the compiler's own source does not pass any `float` variables
to variadic functions. The parser change (accepting `AST_INT_LITERAL` for
float/double globals) adds a new branch that the compiler's own source never
exercises. Bootstrap produced identical output at C0, C1, and C2.
All 1919 tests passed with no source changes needed during bootstrap.

## Result (stage 125)

**Date:** 2026-06-14

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.01250000.00970` | `gcc_Ubuntu_13_3_0` | 1919/1919 |
| C1 | `build/ccompiler-c1` | `00.02.01250000.00971` | `ClaudeC99_v00_02_01250000_00970` | 1919/1919 |
| C2 | `build/ccompiler-c2` | `00.02.01250000.00972` | `ClaudeC99_v00_02_01250000_00971` | 1919/1919 |

## Issues found during stage 131 self-hosting test

One bootstrap failure was surfaced and fixed.

| # | Symptom | Root cause | Fix |
|---|---------|------------|-----|
| 1 | C0→C1 bootstrap of `src/parser.c` failed: `error: call to undefined function 'strtod'` | Stage 126-130 added a call to `strtod` in `src/parser.c` for FP constant expression evaluation, but `test/include/stdlib.h` did not declare `strtod`. | Added `double strtod(const char *nptr, char **endptr);` to `test/include/stdlib.h`. |

After the fix, all 1935 tests passed at C0, C1, and C2 with no further changes needed.

## Result (stage 131)

**Date:** 2026-06-15

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.13100000.00982` | `gcc_Ubuntu_13_3_0` | 1935/1935 |
| C1 | `build/ccompiler-c1` | `00.02.13100000.00983` | `ClaudeC99_v00_02_13100000_00982` | 1935/1935 |
| C2 | `build/ccompiler-c2` | `00.02.13100000.00984` | `ClaudeC99_v00_02_13100000_00983` | 1935/1935 |

## Issues found during stage 132 self-hosting test

None. The change is confined to a single validation guard in the `is_pointer_cmp`
block of `codegen.c`: `is_null_pointer_constant` is replaced by
`is_integer_constant` for the equality-comparison path. The compiler's own
source does not compare pointer operands against non-zero integer constants;
all pointer equality comparisons in the compiler source use either two pointer
operands or the null constant `0`. The new `is_integer_constant` helper is
a three-line pure predicate with no side effects. No new AST node types,
no allocation, no change to register assignment. All 1937 tests passed at
C0, C1, and C2 with no source changes needed.

## Result (stage 132)

**Date:** 2026-06-16

| Step | Binary | Version | BuiltBy | Tests |
|------|--------|---------|---------|-------|
| C0 | `build/ccompiler-c0` | `00.02.13200000.00990` | `gcc_Ubuntu_13_3_0` | 1937/1937 |
| C1 | `build/ccompiler-c1` | `00.02.13200000.00991` | `ClaudeC99_v00_02_13200000_00990` | 1937/1937 |
| C2 | `build/ccompiler-c2` | `00.02.13200000.00992` | `ClaudeC99_v00_02_13200000_00991` | 1937/1937 |

## Known limitation surfaced by self-compilation

Self-hosting works against the current `src/` tree as written, which avoids
two still-unsupported constructs: **inline struct/union literals** (`(T){ … }`)
and **block-scope `static` arrays** (the six register tables in `codegen.c`
were hoisted to file scope rather than relying on this). Both remain future
work but do not block the bootstrap.
