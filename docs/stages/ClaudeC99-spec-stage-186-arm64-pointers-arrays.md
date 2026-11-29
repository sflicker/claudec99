# ClaudeC99 Stage 186 — ARM64 Pointers and Arrays (Phase 6a)

## Goal

Extend the `arm64-macos` backend (`src/codegen_arm64.c`) from scalar `int`/`long`
values (Stage 185) to pointers and arrays:

- pointer objects (locals, parameters, return values, globals, statics) and
  `&`, `*`, `[]`
- pointer arithmetic, pointer difference, pointer comparison, and `++`/`--` on
  pointers
- arrays of `int`, `long`, pointers and arrays (multi-dimensional), with
  initializer lists, at block scope, as block-scope statics and at file scope
- arrays decaying to pointers, including as call arguments
- `sizeof` of any type or expression
- address constants in static initializers (`int *p = &x;`)

This unlocks **ARM64 tier 6**, which has **209** new manifest entries:

- 205 existing tests whose only remaining blocker is pointers or arrays.
- 4 new tests.

Every entry is listed file by file under "Tier 6 set". The x86 targets
(`x86_64-linux`, `x86_64-macos`) must not change.

**Phase 6 is split in two.** The roadmap's Phase 6 also covers structs, unions,
function pointers and string literals. AST analysis of the 742 programs outside
the manifest found 328 that need only Phase 6 features:

| Group | Programs |
|-------|----------|
| Pointers and arrays only (2 of them also use a string literal) | 217 |
| Pointers and arrays, plus structs or unions | 80 |
| Structs or unions only | 17 |
| Function pointers (with pointers) | 14 |

Pointers and arrays are the foundation the rest builds on: an addressing model,
types on expressions, and object layout. They unlock two-thirds of Phase 6 on
their own. This stage does them; **Stage 187 (Phase 6b)** does structs,
unions, function pointers and string literals. See "Roadmap changes".

---

## Scope

### Supported in this stage (in addition to Stage 185)

| Category | Supported |
|----------|-----------|
| Pointer types | Pointer to `int`, `long`, `long long`, `void`, a pointer, or an array, at any depth, with `const` qualifiers anywhere; through typedefs |
| Array types | Arrays of `int`, `long`, `long long`, pointers, or arrays; dimensions from integer constant expressions (folded by the parser) or inferred from the initializer (`int a[] = {...}`); through typedefs |
| Objects | Pointer and array locals; pointer parameters (array parameters arrive as pointers from the parser); pointer return types; pointer and array file-scope objects and block-scope statics, with the Stage 185 linkage rules |
| Operators | `&` on any lvalue; `*`; `a[i]` with any pointer- or array-typed base and any integer index; `ptr + int`, `int + ptr`, `ptr - int`, `ptr - ptr`; `== != < <= > >=` on pointers, and `==`/`!=` between a pointer and an integer constant; `!`, `&&`, `\|\|`, `?:` and conditions on pointers; `++`/`--` and assignment on any lvalue (`*p`, `a[i]`, `a[i][j]`, variables) |
| Initializers | Block scope: any expression for a pointer; initializer lists for arrays, nested per dimension, with the rest of the array zeroed. Static storage: integer constants, `0` for a pointer, address constants (see "Static data") |
| `sizeof` | `sizeof(type)` for any complete type, and `sizeof expr` / `sizeof(expr)` for any expression the backend can type; the operand is never evaluated; an array operand does not decay. Also in block-scope static initializers |
| Calls | Pointer arguments and return values, including arguments after the eighth (8 bytes on the stack, 8-byte aligned); arrays passed as pointers |

### Still rejected (`arm64-macos: <construct> not yet supported`)

- **Phase 6b (Stage 187):**
  - structs and unions (objects, members, `.`, `->`), except as a `sizeof`
    operand or the target of a pointer that is never dereferenced
  - function pointer objects and types (`function pointer type`), indirect
    calls, and function designators used as values
  - string literals, compound literals and designated initializers
- **Phase 7:** loading or storing a `char`, `short`, `_Bool` or `unsigned`
  value, including through a pointer (`char *p` is a valid pointer object, but
  `*p` is rejected with `char type`); arrays of those types; casts; character
  literals; `unsigned` parameters (so `calloc(size_t, size_t)` stays rejected).
- **Phase 8:** floating point. **Phase 9:** varargs.

A pointer object's own type check only looks at the pointer, so `char *p;` and
`struct S *p;` are accepted. The check that matters happens at each load and
store: the accessed type must be `int`, `long`, `long long` (signed) or a
pointer, or the access is rejected with `<kind> type` (`char type`,
`struct type`, `unsigned type`, ...).

`arm64_check_object_type` therefore accepts:

- `int`, `long`, `long long` (signed), as before;
- any pointer, except a pointer to a function (`function pointer type`);
- an array whose innermost element type is one of the above (`<kind> type` for
  anything else, from the innermost element).

---

## Type model

### Types on objects

- `Arm64Local` gains `Type *type`, the object's full type, never `NULL`:
  - a declaration's `full_type` when the parser set it (pointers, arrays);
  - otherwise `type_int()`, `type_long()` or `type_long_long()` from
    `decl_type`.
- `is_long` stays, meaning "a scalar access is 64-bit": `long`, `long long` and
  pointers. It is unused for arrays.
- `Arm64Static` gains `Type *type` and `ASTNode *init` (or a list of evaluated
  values for a block-scope static; see "Static data"), replacing the single
  `value` for anything that is not a scalar.

### Types on expressions

A new pure helper, `Type *arm64_expr_type(cg, e)`, gives an expression's type
without emitting code. It replaces the body of `arm64_expr_is_long`, which
becomes "the value is 64-bit": a `long`, a `long long`, a pointer, or an array
(which decays to a pointer).

| Node | Type |
|------|------|
| Integer literal | `int` or `long` (as before) |
| Variable | the object's `type` (an array stays an array type here) |
| `&x` | pointer to the type of `x` (`&a` for an array `a` is a pointer to the array) |
| `*p` | the element type of `decay(type(p))` |
| `a[i]` | the element type of `decay(type(a))`; if `a` is an integer and `i` a pointer, the operands are swapped (C99 6.5.2.1) |
| `p + n`, `n + p`, `p - n` | `decay(type(p))` |
| `p - q` (two pointers) | `long` |
| comparisons, `&&`, `\|\|`, `!` | `int` |
| other binary and unary operators | the Stage 185 integer rules |
| assignment, `++`, `--` | the type of the target |
| `c ? a : b` | a pointer if either branch is a pointer (the non-constant branch's type when the other is a null pointer constant), otherwise the integer rule |
| comma | the last operand's type |
| direct call | the callee's return type: its `full_type` for a pointer return (the call node carries only `decl_type`), else `int`/`long`/`void` |
| `sizeof` | `long` |

`decay(T)` is `pointer to element` when `T` is an array and `T` otherwise. It
applies to every operand used as a value. The exceptions are the operand of
`sizeof` and of `&`.

`sizeof` yields `unsigned long` in C, and x86 marks it unsigned. The ARM64
backend has no unsigned values until Phase 7, so it treats `sizeof` as a
`long`. Every `sizeof` in the tier-6 set is a small positive constant, used
where signedness cannot matter. Phase 7 makes it unsigned.

---

## Code generation (`src/codegen_arm64.c`)

### Values and addresses

The value model is unchanged: an expression leaves its value in `w0` (int) or
`x0` (long, pointer). An array used as a value leaves its **address** in `x0`.

A new helper, `arm64_addr(cg, e)`, computes the address of an lvalue into `x0`:

| Lvalue | Code |
|--------|------|
| Frame-slot variable | `sub x0, x29, #off` |
| Symbol in this file | `adrp x0, _x@PAGE` then `add x0, x0, _x@PAGEOFF` |
| `extern`-only symbol | `adrp x0, _x@GOTPAGE` then `ldr x0, [x0, _x@GOTPAGEOFF]` |
| `*p` | the value of `p` |
| `a[i]` | the value of `decay(a)` pushed; the index evaluated, then `sxtw x0, w0` if it is an `int`; scaled by the element size; popped into `x1`; `add x0, x1, x0` |

Scaling by `n` bytes: `lsl x0, x0, #k` when `n == 2^k` (no code for 1);
otherwise `mov x9, #n` then `mul x0, x0, x9`. The same scaling is used for
pointer arithmetic and `++`/`--`.

Loads and stores through an address use the accessed type (see "Scope" for the
types allowed):

| Type | Load from `[x0]` | Store `w0`/`x0` to `[x1]` |
|------|------------------|---------------------------|
| `int` | `ldr w0, [x0]` | `str w0, [x1]` |
| `long`, `long long`, pointer | `ldr x0, [x0]` | `str x0, [x1]` |
| array | no load; the address is the value | (not assignable) |

A **scalar variable** keeps the Stage 185 direct access (`arm64_var_access`), so
the code for every program in tiers 1–5 stays the same. `arm64_addr` is used
for `&`, `*`, `[]`, array-valued variables, and assignment or `++`/`--` on a
target that is not a variable.

### Operators

- **`&x`:** `arm64_addr(x)`.
- **`*p` and `a[i]` as values:** `arm64_addr`, then the load for the element
  type. An element that is itself an array is not loaded (a row of a 2-D array
  decays to a pointer to its first element).
- **Assignment to a non-variable target:** `arm64_addr(lhs)`, pushed; the right
  operand evaluated and converted to the target type; the address popped into
  `x1`; stored. The value stays in `w0`/`x0` as the result.
- **Conversion to a pointer type** (assignment, initializer, argument,
  `return`): a pointer or a decayed array needs no code; an integer (a null
  pointer constant) is widened with `sxtw` if it is an `int`.
- **`p ± n`:** the pointer pushed; `n` sign-extended and scaled; popped;
  `add`/`sub`. For `n + p`, evaluate in source order and scale `n`.
- **`p - q`:** `sub x0, x0, x1`, then divided by the element size: `asr x0, x0,
  #k` for `2^k`, otherwise `mov x9, #n` and `sdiv x0, x0, x9`. The result is a
  `long`.
- **Pointer comparisons:** a 64-bit `cmp`. `==`/`!=` use `eq`/`ne`; the
  relational operators use the **unsigned** condition codes `lo`, `ls`, `hi`,
  `hs`. A pointer compared with an integer constant widens the constant first.
- **`++`/`--` on a pointer:** steps by the element size.
- **`++`/`--` on a non-variable target:** `arm64_addr` then `mov x1, x0`; load
  from `[x1]` into `x0`; step into `x2`; store `x2` to `[x1]`; the result is
  `x2` (prefix, moved to `x0`) or the loaded value (postfix).
- **Conditions** (`if`, loops, `!`, `&&`, `||`, `?:`) on a pointer test `x0`,
  which follows from `arm64_expr_is_long` being true for pointers.

The parser lowers `a[i] += b` to `a[i] = a[i] + b` by cloning the lvalue, so a
side effect in the lvalue runs twice. The x86 backend sees the same tree; this
stage does not change that.

### Errors

The backend repeats only the x86 checks it needs in order to generate code,
with the x86 messages:

| Construct | Error |
|-----------|-------|
| `*e` where `e` is not a pointer or array | `error: cannot dereference non-pointer value` |
| `*p` where `p` is `void *` | `error: cannot dereference void pointer` |
| `a[i]` with no pointer or array operand | `error: subscript base is not a pointer or array` |
| `a[i]` on a `void *` | `error: cannot subscript void pointer` |
| `a[i]` with a non-integer index | `error: array subscript index must be an integer` |

The x86 backend also diagnoses invalid pointer *combinations* during code
generation: incompatible pointer types in assignment or comparison, a relational
comparison between a pointer and an integer, a pointer compared with a
non-constant integer, and discarded qualifiers. Those programs are invalid, and
`test/invalid` runs only on the x86 targets. The ARM64 backend does **not**
repeat these checks in this stage (see "Roadmap changes", open items).

### Frame layout

- `arm64_alloc_slot(next_offset, size, align)` replaces the `is_long` form:
  `next_offset = round_up(next_offset + size, align)`, and the object starts at
  `x29 - next_offset` (element 0 at the lowest address). For `int` and `long`
  this is the Stage 182 layout, so existing frames do not change.
- Arrays use their type's size and alignment. Pointers are 8/8.
- The 4095-byte frame limit stays. No tier-6 program comes close to it.

### Block-scope declarations

- **Pointer with an initializer:** converted to the pointer type and stored.
- **Array with an initializer list:**
  1. Zero the whole object: `str xzr` for each 8 bytes and `str wzr` for a
     4-byte remainder, through `arm64_addr` or `x29`-relative addressing.
  2. Store each initializer, in order, at its element's offset. A nested list
     initializes a sub-array. The parser has already checked the element
     counts and inferred `[]` lengths.
- **Array without an initializer:** no code.

### Calls and parameters

- `arm64_check_param` accepts pointer parameters (any pointer except a
  pointer to a function).
- Pointer arguments are passed in `x<n>`. After the eighth argument a pointer
  takes 8 bytes at 8-byte alignment in the packed area (Stage 184's
  `arm64_stack_arg_offset` with `is_long` = 1).
- A pointer return type is accepted, and its value is returned in `x0`.
- An argument whose parameter is a pointer is converted to the pointer type
  (an array decays; `0` widens).

### `sizeof`

- **`sizeof(type)`:** the type's size: `full_type->size` when the parser set
  it (arrays, structs, unions), otherwise the size of `decl_type`.
- **`sizeof expr`:** the size of `arm64_expr_type(operand)`, without decay and
  without emitting any code for the operand. An operand the backend cannot type
  is rejected by construct name.
- The result is loaded with `arm64_emit_load_imm` as a `long`.
- In a block-scope static initializer, `arm64_eval_const_init` accepts both
  forms and gives the same value. It gains a `cg` parameter for the variable
  lookups.

---

## Static data

### Which initializers are allowed

For a file-scope object or a block-scope static of a pointer or array type, each
scalar initializer must be one of:

| Initializer | Emitted as |
|-------------|------------|
| `AST_INT_LITERAL` (folded by the parser at file scope) | `.long` / `.quad` |
| A constant expression (block-scope statics, through `arm64_eval_const_init`) | `.long` / `.quad` |
| `0` for a pointer | `.quad 0` |
| `&x`, where `x` has static storage | `.quad _x` |
| `&a[k]` with a constant `k` | `.quad _a+<k * element size>` |
| `a`, an array with static storage, as a pointer value | `.quad _a` |

`x` may be a file-scope object (defined or `extern`-only) or a block-scope
static (`_f.x.<n>`). Anything else is rejected by construct name.

An array's initializer list is nested per dimension. Elements without an
initializer are zero.

### Emission

Data still goes after the last function, in the Stage 185 order. An object of
size `S` and alignment `A`:

```
	.section	__DATA,__data
	.globl	_xs                         ; not for static / block-scope statics
	.p2align	2                       ; log2(A)
_xs:
	.long	1
	.long	2
	.space	8                           ; zero-filled remainder
	.globl	_p
	.p2align	3
_p:
	.quad	_xs+8                       ; &xs[2]

.zerofill __DATA,__bss,_buf,40,2        ; uninitialized: size S, log2(A)
```

All of these forms (`.space`, `.quad _sym+off`, `.quad _f.x.<n>`, and
`.quad` of a libSystem symbol) were checked by assembling, linking and running
with `clang -arch arm64`.

### File-scope merging

The Stage 185 pre-pass carries over. The type comes from the first declaration
that gives a complete type, so `extern int data[];` followed by
`int data[5] = {...};` gives a 5-element array.

---

## Unchanged

- **x86 backends:** only `src/codegen_arm64.c` and `include/codegen_arm64.h`
  change.
- **Scalar code:** tiers 1–5 produce the same ARM64 code as Stage 185.

---

## Part — Test infrastructure

- `test/valid/arm64_tiers.txt`: add a `# Tier 6 — Phase 6a (stage 186)` section
  with the **209** entries below, one `6 <path>.c` line each.
- No runner changes.
- **Rule for unexpected failures:** if a tier-6 candidate fails after
  implementation for a reason outside this stage (a blocker the analysis
  missed), remove it from the manifest. List it, with its blocker, in the
  milestone. Do not widen the stage's scope to fix it.

---

## Tests

New target-neutral tests. They run on every target and join tier 6. The expected
values were checked with Apple clang (native arm64) and with the current
x86_64-macos backend.

1. **`pointers/test_ptr_diff_and_compare__3.c`**: pointer difference is scaled
   by the element size; relational operators on pointers.
   ```c
   /* Pointer subtraction gives an element count (the byte distance divided by
    * the element size); relational operators order pointers into one array. */
   int main(void) {
       long a[8];
       long *p = &a[1];
       long *q = &a[4];
       if (!(p < q) || p >= q || q <= p || !(q > p))
           return 0;
       return q - p;
   }
   ```
2. **`pointers/test_ptr_negative_index__5.c`**: a negative `int` index is
   sign-extended before scaling.
   ```c
   /* A negative int index is sign-extended before it is scaled, so p[-k]
    * reaches back into the array, for int and long elements alike. */
   int main(void) {
       int a[4] = {1, 2, 3, 4};
       long b[3] = {10, 20, 30};
       int *p = &a[3];
       long *q = b + 2;
       int k = -2;
       return p[k] + (q[-1] == 20) * 3;
   }
   ```
3. **`functions/test_pointer_stack_args__42.c`**: pointer arguments after the
   eighth, on the stack.
   ```c
   /* Pointer arguments after the eighth are passed on the stack as 8-byte
    * values, in both the caller and the callee. */
   long pick(int a, int b, int c, int d, int e, int f, int g, int h,
             int *p, long *q) {
       return a + b + c + d + e + f + g + h + *p + *q;
   }

   int main(void) {
       int x = 2;
       long y = 4;
       return pick(1, 2, 3, 4, 5, 6, 7, 8, &x, &y);
   }
   ```
4. **`pointers/test_ptr_inc_dec_scaled__1.c`**: `++`/`--` on `int *` and
   `long *`, prefix and postfix, and `*p++`.
   ```c
   /* ++ and -- on a pointer step by the element size; *p++ reads the element
    * and then advances the pointer. */
   int main(void) {
       long a[4] = {5, 6, 7, 8};
       int b[3] = {1, 2, 3};
       long *p = a;
       int *q = &b[2];
       long first = *p++;
       ++p;
       int last = *q--;
       --q;
       return first == 5 && *p == 7 && last == 3 && *q == 1 && p - a == 2;
   }
   ```

---

## Tier 6 set (209 entries, from AST analysis of all of `test/valid`)

The 742 `test/valid` programs outside the manifest were tagged with every
feature they use:

- From `--print-ast`: node kinds, local declaration types, the return and
  parameter types of each function defined, and the prototype types of each
  function called.
- From the comment-stripped source: `unsigned`, `size_t`, `uintN_t`, unsigned
  literal suffixes, `char`/`short`/`_Bool`/`bool`, `float`/`double`, `...`
  and `va_*`, which the AST printer does not show.

Each feature maps to a phase: pointers, arrays, initializer lists and `sizeof`
to 6a; structs, unions, compound literals, designated initializers, function
pointers and string literals to 6b; narrow, unsigned and cast to 7; floating
point to 8; varargs to 9. 215 programs need only 6a features (the 217 in the
pointer/array group, less 2 that use a string literal). Two adjustments give
the 205 existing entries:

- **Removed, 9 programs that declare function-pointer objects** without calling
  through them (Phase 6b): `declarations/test_tentative_two_static_fnptr__0`
  and the eight `functions/test_func_ptr_*` tests.
- **Removed, `stdlib/test_calloc__0`:** `calloc` takes `size_t` (`unsigned
  long`) parameters (Phase 7). The header typedef hides this from the source
  scan.

The other three `stdlib/` entries need only pointers: `errno` is
`(*__error())` in `test/include/errno.h`, `jmp_buf` is `long[32]`, and `time`
takes a `time_t *`. The two `structs/` entries only take `sizeof` of a struct
type.

| Directory | Existing | New |
|-----------|----------|-----|
| pointers | 73 | 3 |
| arrays | 45 | — |
| declarations | 31 | — |
| expressions | 29 | — |
| functions | 8 | 1 |
| typedefs | 8 | — |
| stdlib | 3 | — |
| assignment | 2 | — |
| misc | 2 | — |
| structs | 2 | — |
| control_flow | 1 | — |
| preprocessor | 1 | — |
| **Total** | **205** | **4** |

Use the exact filenames, with `.c` appended, in the manifest.

- **pointers/:** test_addr_of_and_deref__7, test_address_index_subscript_expression_2__17, test_address_index_subscript_expression_3__42, test_address_index_subscript_expression__42, test_deref_postfix_inc__42, test_global_ptr_addr_const__37, test_global_ptr_array_elem_addr__11, test_grouped_double_ptr__9, test_grouped_ptr_extern__17, test_grouped_ptr_file_scope__5, test_grouped_ptr_local__7, test_grouped_ptr_param__13, test_grouped_ptr_static__11, test_local_pointer_expr__42, test_multiple_writes_through_pointer__3, test_nested_dereference__9, test_nested_dereference_write__8, test_nested_pointer_param__11, test_not_pointer__0, test_null_eq_pointer__1, test_null_pointer_init__0, test_null_pointer_return__1, test_pointer_arithmetic__42, test_pointer_assignment_and_modification__40, test_pointer_dereference__42, test_pointer_double_decl__0, test_pointer_eq_null__1, test_pointer_eq_same__1, test_pointer_in_function_call__42, test_pointer_int_decl__0, test_pointer_long_decl__0, test_pointer_neq_diff__1, test_pointer_neq_null__1, test_pointer_param_read__7, test_pointer_param_write__9, test_pointer_return__7, test_pointer_return_nested__5, test_pointer_to_array_file_scope_decl__0, test_pointer_to_array_param__13, test_pointer_triple_decl__0, test_pointer_with_array_index__42, test_pointer_with_int_local__0, test_ptr_arith_deref_offset__30, test_ptr_arith_int_plus_one__42, test_ptr_arith_long_minus_one__17, test_ptr_arith_long_plus_one__42, test_ptr_array_decay__30, test_ptr_array_element_reassign__7, test_ptr_array_int__30, test_ptr_array_mutate_through__30, test_ptr_array_slot_reassign__22, test_ptr_array_typedef__11, test_ptr_array_void_null__42, test_ptr_array_void_ptr__42, test_ptr_bounds__42, test_ptr_compound_add__30, test_ptr_compound_sub__10, test_ptr_diff_int__3, test_ptr_eq_nonnull_int_const__0, test_ptr_ge_eq__1, test_ptr_gt__1, test_ptr_le_eq__1, test_ptr_lt__1, test_ptr_postfix_inc__20, test_ptr_prefix_dec__20, test_ptr_subscript_int_3__15, test_ptr_subscript_offset__15, test_ptr_walk_le__5, test_ptr_walk_lt__15, test_static_ptr_addr_const__51, test_void_ptr_assign__42, test_write_then_read_through_pointer__5, test_write_through_pointer__9
- **arrays/:** test_1_by_2_array__42, test_2_by_1_array__42, test_2_by_3_array__42, test_3_by_4_array__42, test_array_compound_sum_without_loop__42, test_array_decay_int_param__42, test_array_decay_long_param__42, test_array_decay_pointer_init__37, test_array_dynamic_indexing__10, test_array_index_int_3__15, test_array_index_long_2__42, test_array_index_via_pointer2__4, test_array_index_via_pointer3__6, test_array_index_via_pointer__2, test_array_initializer_list__6, test_array_int_3__0, test_array_mixed_locals__0, test_array_of_pointers__0, test_array_of_pointers__16, test_array_partial_initializer__5, test_array_passed_by_pointer__6, test_array_sum__42, test_array_sum_with_loop2__42, test_array_sum_with_loop__42, test_array_sum_without_loop2__42, test_array_sum_without_loop3__42, test_array_sum_without_loop4__42, test_array_sum_without_loop__42, test_array_with_init__42, test_extern_incomplete_array__0, test_int_array__42, test_local_array_dim_const_expr__42, test_local_multi_with_nested__42, test_multi_array2__40, test_multi_array__20, test_multi_array_dim_const_expr__42, test_multi_array_index_via_pointer__20, test_multidim_3d__42, test_multidim_array_2x2__10, test_multidim_array_basic__42, test_postfix_inc_array_elem__42, test_simple_array_access2__30, test_simple_array_access3__30, test_simple_array_access__30, test_two_array_adds__42
- **declarations/:** test_auto_storage_class__27, test_block_static_2d_array_initialized__0, test_block_static_2d_array_persist__0, test_block_static_2d_array_uninitialized__0, test_block_static_array_initialized__0, test_block_static_array_persists__0, test_block_static_array_uninitialized__0, test_block_static_const_expr_equality__0, test_block_static_const_expr_sizeof__0, test_const_addr_discard_warning__0, test_const_void_ptr__0, test_decl_list_double_ptr_chain__42, test_decl_list_mixed_pointer__7, test_decl_list_null_ptr_second__5, test_decl_list_ptr_chain_all_init__3, test_decl_list_ptr_deref_init__9, test_decl_list_ptr_init_fwd__7, test_decl_list_two_ptrs__15, test_file_scope_int_array_init__60, test_global_array__42, test_global_array__9, test_global_array_dim_macro_plus_1__42, test_global_array_dim_multiply__42, test_global_array_with_init__42, test_global_array_with_nested_init__42, test_global_array_with_small_init__42, test_global_pointer__42, test_global_pointer__5, test_global_pointer_null_init__87, test_register_storage_class__27, test_typedef_array_dim_const_expr__42
- **expressions/:** test_conditional_pointer_cond__42, test_sizeof_arr_no_decay__20, test_sizeof_array_int__40, test_sizeof_array_long__80, test_sizeof_array_ptr__80, test_sizeof_array_type_name__40, test_sizeof_const_int__1, test_sizeof_expr_array_elem_int__4, test_sizeof_expr_deref_int_ptr__4, test_sizeof_expr_deref_long_ptr__8, test_sizeof_expr_int_ptr__8, test_sizeof_expr_int_var__4, test_sizeof_expr_long_plus_int__8, test_sizeof_expr_long_var__8, test_sizeof_expr_no_eval_assign__1, test_sizeof_expr_no_eval_postfix__1, test_sizeof_expr_no_eval_ptr_assign__1, test_sizeof_expr_noparen_int__4, test_sizeof_expr_noparen_long__8, test_sizeof_global_arr_add_int__8, test_sizeof_int__4, test_sizeof_int_add_int__4, test_sizeof_int_ptr__8, test_sizeof_local_arr_add_int__8, test_sizeof_long__8, test_sizeof_long_long__8, test_sizeof_ptr_add_int__8, test_sizeof_ptr_sub_int__8, test_sizeof_ptr_sub_ptr__8
- **functions/:** test_array_param_bound_to_unbound_compat__0, test_array_param_compat_bracket3_ptr__9, test_array_param_unbound_ptr_compat__6, test_proto_identity_ptr__7, test_stack_arg_pointer__42, test_void_fn_bare_return__12, test_void_fn_ptr_mutation__37, test_void_func__42
- **typedefs/:** test_typedef_array_basic__10, test_typedef_array_multi__8, test_typedef_array_ptr__7, test_typedef_array_sizeof_int__16, test_typedef_ptr_chained__9, test_typedef_ptr_global__9, test_typedef_ptr_int__7, test_typedef_sizeof__4
- **stdlib/:** test_errno_einval__1, test_setjmp_sizeof__1, test_time_time__1
- **assignment/:** test_assign_through_pointer_var__3, test_compound_assign_deref__42
- **misc/:** test_sizeof_int__4, test_sizeof_int_type__4
- **structs/:** test_nested_struct_sizeof__16, test_struct_sizeof_point__8
- **control_flow/:** test_for_decl_pointer__42
- **preprocessor/:** test_pp_define_array__42
- **New:** pointers/test_ptr_diff_and_compare__3, pointers/test_ptr_negative_index__5, functions/test_pointer_stack_args__42, pointers/test_ptr_inc_dec_scaled__1

`misc/test_sizeof_int__4` and `expressions/test_sizeof_int__4` are different
files with the same name; both are entries.

### Still out of scope

After this stage, 537 `test/valid` programs remain outside the manifest:

| Earliest phase | Programs |
|----------------|----------|
| 6b | 122 |
| 7 | 283 (including `test_calloc__0`) |
| 8 | 96 |
| 9 | 34 |
| x86-only | 2 |

The two x86-only programs are `test_pp_predef_x86_64_ifdef__42` and
`test_target_platform_macros__42`, which check x86 predefined macros and are
never ARM64 entries. These counts come from the same approximate tagging and
are a guide for Stage 187 planning, not a commitment.

---

## Roadmap changes

Update `docs/outlines/arm64-macos-backend-roadmap.md` with this spec:

- **Phase 6** becomes two phases:
  - **Phase 6a — Pointers and Arrays (Stage 186):** the goal above, a "Stage
    186 scope" paragraph, and the addressing table from "Values and
    addresses". Replace the roadmap's `ldr x0, [x1, x2, lsl #3]` sketch with
    the scaled `add` that is actually used.
  - **Phase 6b — Structs, Unions, Function Pointers and Strings (Stage 187):**
    struct and union layout (same as x86), `.` and `->`, struct copy, compound
    literals, designated initializers, structs passed and returned by value
    under the Apple ABI (up to 16 bytes in `x0`/`x1`, larger by hidden pointer,
    with `x8` for a returned struct), function pointers (`adrp`/`add` then
    `blr`), and string literals (`__TEXT,__cstring` plus `.asciz`).
- **Later phases shift by one stage and one tier:** Phase 7 → Stage 188, tier
  8; Phase 8 → Stage 189, tier 9; Phase 9 → Stage 190, tier 10; Phase 10 →
  Stage 191, tier 11.
- **Tier-to-category mapping:** row 6 becomes "Phase-6a files from all of
  `test/valid` (209 entries; see Stage 186 spec)"; add row 7 for Phase 6b;
  renumber the later rows.
- **Implementation Progress:** split row 6 into 6a (186) and 6b (187); shift the
  later stage numbers.
- **Open items:**
  - The ARM64 backend does not repeat x86's pointer-compatibility diagnostics;
    `test/invalid` runs only on x86.
  - `sizeof` is a signed `long` on ARM64 until Phase 7.

---

## `src/version.c`

`VERSION_STAGE "01860000"`.

---

## Acceptance criteria

1. **Native ARM64:** on macOS ARM64,
   `TARGET=arm64-macos ARM64_TIER=6 ./test/valid/run_tests.sh` reports **776 of
   1310 in scope** (567 through tier 5 + 209 tier-6), with **776/776 passing
   natively**. `ARM64_TIER=5` still gives 567/567, `ARM64_TIER=4` 506/506,
   `ARM64_TIER=3` 441/441, `ARM64_TIER=2` 73/73 and `ARM64_TIER=1` 5/5.
   - Any manifest removal under the "unexpected failures" rule lowers these
     counts; record it in the milestone.
2. **Default macOS suite** (`x86_64-macos`, Rosetta): all portable tests pass
   (2186 + 4 new valid = 2190).
3. **`test_arm64_skeleton_asm`** still passes. Its probe is a `double` local
   (Phase 8).
4. **ARM64 output for tiers 1–5** is unchanged from Stage 185.01, apart from
   `__DATE__`/`__TIME__`.
5. **Linux-target `.asm`:** byte-identical to Stage 185.01 for all test
   sources, apart from `__DATE__`/`__TIME__` and the new tests. Since the
   defect 2/3 fixes, clang-built and self-hosted compilers give the same
   output, so either may be compared.
6. **macOS self-host** (`./build.sh --mode=self-host`) passes C0→C1→C2. The
   expanded `src/codegen_arm64.c` must self-compile; avoid casts to a typedef
   name followed by `**` (Stage 185 finding).
7. **Linux self-host:** still pending. Record the status.

## Out of scope

- Everything listed under "Still rejected" (Phase 6b and later)
- Frames larger than 4095 bytes
- Repeating x86's pointer-compatibility diagnostics
- Variable-length arrays (not supported by the compiler)
- Making `sizeof` unsigned (Phase 7)
