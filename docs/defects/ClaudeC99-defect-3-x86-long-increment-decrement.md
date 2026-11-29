# ClaudeC99 defect 3 — x86: `++`/`--` on a `long` variable computes in 32 bits

**Found:** 2026-11-25, while planning Stage 185 (ARM64 Phase 5). A candidate
tier-5 test failed on the `x86_64-macos` target.
**Affects:** the x86 backend (`src/codegen.c`), on both `x86_64-linux` and
`x86_64-macos`. The ARM64 backend is not affected.
**Status:** fixed (2026-11-28), together with defect 2.

## The bug

```c
long g = 5000000000L;
int main(void) {
    long v = 5000000000L;
    v++;
    g--;
    return (v == 5000000001L) + 2 * (g == 4999999999L);
}
```

- **Expected exit code:** 3. **x86 result:** 0. **arm64 result:** 3.
- **Scope:** prefix and postfix `++`/`--` on a named `long`, `long long` or
  `unsigned long long` variable: a local, a block-scope `static`, or a global.
  Values inside the 32-bit range happen to come out right, which is why no
  existing test caught it. `++`/`--` on other lvalues (`a[i]`, `s.m`, `p->m`,
  `*p`) goes through `codegen_inc_dec_general`, which was already correct.
- **Cause:** the `AST_PREFIX_INC_DEC` and `AST_POSTFIX_INC_DEC` branches of
  `codegen_expression` handle a plain variable (`AST_VAR_REF`) themselves. For
  any non-pointer variable they emitted `add eax, 1` / `sub eax, 1` and stored
  with `src_is_long = 0`, so an 8-byte variable got `movsxd rax, eax`: the upper
  32 bits were replaced by the sign of bit 31. The postfix form also saved the
  old value in `ecx`, and both forms reported the result type as `int`.

## Fix

A small helper, `emit_int_step`, steps `rax` for an 8-byte variable and `eax`
otherwise. The four plain-variable branches (prefix/postfix × local/global)
use it, store with `src_is_long` set for 8-byte variables, save and restore
the postfix old value in `rcx`, and report the variable's own type as the
result type. Variables narrower than 8 bytes generate the same code as before.

## Test

- `assignment/test_long_inc_dec_wide__1.c`: prefix and postfix, increment and
  decrement, on a local, a global and a block-scope `static`, checking both the
  stored value and the expression's value with values outside the 32-bit range.
  Added to `test/valid/arm64_tiers.txt` at tier 5.
