#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "codegen.h"
#include "type.h"
#include "util.h"

/* Stage 179: return the C symbol prefix for the current target:
 * "_" for Mach-O (macOS), "" for ELF (Linux). */
static const char *sp(const CodeGen *cg) {
    return cg->target_macho ? "_" : "";
}

/* SysV AMD64 integer argument/parameter registers, by operand width.
 * Stage 92: hoisted to file scope (from block-scope `static` locals) so the
 * compiler can self-compile — it does not yet support block-scope static
 * arrays. Semantics are unchanged: these are immutable internal lookup tables. */
static const char *arg_regs[6]      = { "rdi", "rsi", "rdx", "rcx", "r8",  "r9"  };
static const char *param_regs_8[6]  = { "dil", "sil", "dl",  "cl",  "r8b", "r9b" };
static const char *param_regs_16[6] = { "di",  "si",  "dx",  "cx",  "r8w", "r9w" };
static const char *param_regs_32[6] = { "edi", "esi", "edx", "ecx", "r8d", "r9d" };
static const char *param_regs_64[6] = { "rdi", "rsi", "rdx", "rcx", "r8",  "r9"  };

static int type_kind_bytes(TypeKind kind) {
    switch (kind) {
    case TYPE_VOID:     return 0; /* never directly allocated */
    case TYPE_BOOL:     return 1;
    case TYPE_CHAR:     return 1;
    case TYPE_SHORT:    return 2;
    case TYPE_INT:      return 4;
    case TYPE_LONG:               return 8;
    case TYPE_LONG_LONG:          return 8;
    case TYPE_UNSIGNED_LONG_LONG: return 8;
    case TYPE_FLOAT:              return 4;
    case TYPE_DOUBLE:             return 8;
    case TYPE_POINTER:            return 8;
    case TYPE_ARRAY:              return 0; /* size lives on full_type; caller uses that */
    case TYPE_FUNCTION:           return 0; /* never directly allocated; base of FP pointer */
    case TYPE_STRUCT:             return 0; /* size lives on full_type; caller uses that */
    case TYPE_UNION:              return 0; /* size lives on full_type; caller uses that */
    }
    return 4;
}

/* Stage 109: true when the type is float or double. */
static int type_is_fp(TypeKind k) {
    return k == TYPE_FLOAT || k == TYPE_DOUBLE;
}

/* Stage 109: per-translation-unit float/double literal entry for deduplication. */
typedef struct {
    const char *raw_text; /* raw literal text as parsed (e.g. "1.5f", "3.14") */
    int label;            /* Lfc<N> index */
    int is_double;        /* 1 = dq (double), 0 = dd (float) */
} FpLiteral;

static int is_struct_or_union_kind(TypeKind k) {
    return k == TYPE_STRUCT || k == TYPE_UNION;
}

/*
 * Stage 91-01: SysV AMD64 classification for a struct/union passed or returned
 * by value. This compiler has no floating-point types, so every eightbyte is
 * INTEGER class. A struct of 1..8 bytes occupies one GP eightbyte; 9..16 bytes
 * two GP eightbytes; anything larger is MEMORY class (passed on the stack and
 * returned through a hidden pointer). Returns the GP eightbyte count for a
 * register-class struct, or 0 for a memory-class (or unsized) one.
 */
static int struct_reg_eightbytes(Type *st) {
    if (!st) return 0;
    int sz = st->size;
    if (sz <= 0 || sz > 16) return 0;
    return (sz > 8) ? 2 : 1;
}

/* True when the function's return type is a memory-class (>16 byte) struct,
 * which the SysV ABI returns via a hidden pointer passed in rdi. */
static int return_is_memory_struct(ASTNode *fn_decl) {
    return fn_decl && is_struct_or_union_kind(fn_decl->decl_type) &&
           fn_decl->full_type && fn_decl->full_type->size > 16;
}

/*
 * Stage 91-01: emit a byte-for-byte block copy of `nbytes` bytes from the
 * address in rsi to the address in rdi. Uses `rep movsb`, which advances and
 * thus clobbers rcx, rsi, and rdi (the SysV ABI keeps the direction flag
 * clear, and this code never sets it, so a forward copy is correct).
 */
static void emit_struct_copy(CodeGen *cg, int nbytes) {
    fprintf(cg->output, "    mov rcx, %d\n", nbytes);
    fprintf(cg->output, "    rep movsb\n");
}

/* Count the leading AST_PARAM children of a function declaration node. */
static int count_params(ASTNode *fn_decl) {
    int n = 0;
    if (!fn_decl) return 0;
    while (n < fn_decl->child_count && fn_decl->children[n]->type == AST_PARAM)
        n++;
    return n;
}

/*
 * Stage 91-01: per-argument placement under the SysV AMD64 ABI, shared by the
 * call site and the callee prologue so both agree on register/stack layout.
 */
typedef struct {
    int is_struct;   /* argument is a struct/union value */
    int is_fp;       /* argument is a floating-point type */
    int mem;         /* passed on the stack (memory class or out of registers) */
    int nbytes;      /* object size in bytes (8 for scalars/pointers) */
    int gp_start;    /* first GP register index (0=rdi..5=r9), or -1 if not GP */
    int gp_count;    /* number of GP registers consumed (>=1) when in registers */
    int xmm_idx;     /* Stage 112: XMM register index (0-7) for FP args, else -1 */
    int stack_off;   /* byte offset within the outgoing stack-arg area if on stack */
} ArgSlot;

typedef struct {
    int sret;        /* hidden return pointer occupies rdi */
    int stack_bytes; /* total bytes of stack-passed arguments (each 8-aligned) */
    int count;
    ArgSlot items[MAX_CALL_LAYOUT_ITEMS];
} CallLayout;

/* Forward declarations needed by compute_call_layout (stage 130). */
static LocalVar  *codegen_find_var(CodeGen *cg, const char *name);
static GlobalVar *codegen_find_global(CodeGen *cg, const char *name);

/*
 * Compute argument placement for a call to `fn_decl` (which may be NULL for an
 * undeclared/libc callee) with `nargs` actual arguments. Struct/union value
 * parameters are classified per their declared full type; FP parameters go in
 * XMM registers (xmm0–xmm7); arguments beyond the declared parameters
 * (variadic extras) are classified by `actual_types[i]` (caller-supplied
 * from expr_result_type); NULL means default GP for all extras.
 */
static void compute_call_layout(CallLayout *L, ASTNode *fn_decl, int nargs,
                                ASTNode *call_node,
                                const TypeKind *actual_types,
                                CodeGen *cg) {
    if (nargs > MAX_CALL_LAYOUT_ITEMS) {
        compile_error("error: call has %d arguments; max supported is %d\n",
                nargs, MAX_CALL_LAYOUT_ITEMS);
    }
    int num_params = count_params(fn_decl);
    L->sret = return_is_memory_struct(fn_decl);
    L->count = nargs;
    int gp_next = L->sret ? 1 : 0;
    int xmm_next = 0;
    int stack_off = 0;
    for (int i = 0; i < nargs; i++) {
        ArgSlot *s = &L->items[i];
        s->gp_start = -1; s->gp_count = 0; s->xmm_idx = -1;
        s->stack_off = -1; s->mem = 0;
        ASTNode *p = (i < num_params) ? fn_decl->children[i] : NULL;

        /* For variadic extras (p==NULL), use caller-supplied actual_types. */
        TypeKind actual_kind = TYPE_LONG; /* default GP for unknown extras */
        Type *actual_full_type = NULL;
        if (!p && actual_types)
            actual_kind = actual_types[i];
        else if (!p && call_node && i < call_node->child_count)
            actual_kind = call_node->children[i]->decl_type;
        if (!p && call_node && i < call_node->child_count)
            actual_full_type = call_node->children[i]->full_type;
        /* Stage 130: if the actual arg is a struct/union var, look up its full
         * type in the symbol tables so struct_reg_eightbytes can get the size. */
        if (!p && !actual_full_type && is_struct_or_union_kind(actual_kind)
                && cg && call_node && i < call_node->child_count) {
            ASTNode *arg = call_node->children[i];
            if (arg->type == AST_VAR_REF) {
                LocalVar *lv = codegen_find_var(cg, arg->value);
                if (lv) actual_full_type = lv->full_type;
                else {
                    GlobalVar *gv = codegen_find_global(cg, arg->value);
                    if (gv) actual_full_type = gv->full_type;
                }
            }
        }

        int is_struct = p ? is_struct_or_union_kind(p->decl_type)
                          : is_struct_or_union_kind(actual_kind);
        int is_fp = p ? type_is_fp(p->decl_type) : type_is_fp(actual_kind);
        s->is_struct = is_struct;
        s->is_fp = is_fp;

        if (is_struct) {
            Type *st = p ? p->full_type : actual_full_type;
            int sz = st ? st->size : 0;
            int ebs = struct_reg_eightbytes(st);
            s->nbytes = sz;
            if (ebs > 0 && gp_next + ebs <= 6) {
                s->gp_start = gp_next; s->gp_count = ebs; gp_next += ebs;
            } else {
                s->mem = 1;
                s->stack_off = stack_off;
                stack_off += (sz + 7) & ~7;
            }
        } else if (is_fp) {
            s->nbytes = p ? type_kind_bytes(p->decl_type) : 8;
            if (xmm_next < 8) {
                s->xmm_idx = xmm_next++;
            } else {
                s->mem = 1; s->stack_off = stack_off; stack_off += 8;
            }
        } else {
            s->nbytes = 8;
            if (gp_next < 6) {
                s->gp_start = gp_next++; s->gp_count = 1;
            } else {
                s->mem = 1; s->stack_off = stack_off; stack_off += 8;
            }
        }
    }
    L->stack_bytes = stack_off;
}

/*
 * Emit instructions to convert the value currently in rax/eax from
 * `src` to `dst` following assignment-style rules: widen with
 * sign-extend, narrow by sign-extending the low byte/word back into
 * eax, or no-op when the two kinds are the same size. Narrowing to
 * int (4 bytes) is implicit because eax already holds the low 32
 * bits of rax. Used at call sites (argument → parameter) and at
 * return statements (expression → declared return type).
 */
static void emit_convert(CodeGen *cg, TypeKind src, TypeKind dst) {
    /* Stage 110: FP↔int and FP↔FP conversions.
     * Convention: FP values live in xmm0; integer values live in rax/eax. */
    if (src == dst) return;
    if (!type_is_fp(src) && type_is_fp(dst)) {
        /* int/long in rax → float/double in xmm0 */
        if (dst == TYPE_FLOAT)
            fprintf(cg->output, "    cvtsi2ss xmm0, rax\n");
        else
            fprintf(cg->output, "    cvtsi2sd xmm0, rax\n");
        return;
    }
    if (type_is_fp(src) && !type_is_fp(dst)) {
        /* float/double in xmm0 → int/long in rax (truncate toward zero) */
        if (src == TYPE_FLOAT)
            fprintf(cg->output, "    cvttss2si rax, xmm0\n");
        else
            fprintf(cg->output, "    cvttsd2si rax, xmm0\n");
        return;
    }
    if (src == TYPE_FLOAT && dst == TYPE_DOUBLE) {
        fprintf(cg->output, "    cvtss2sd xmm0, xmm0\n");
        return;
    }
    if (src == TYPE_DOUBLE && dst == TYPE_FLOAT) {
        fprintf(cg->output, "    cvtsd2ss xmm0, xmm0\n");
        return;
    }
    /* Integer-to-integer size conversion (original logic). */
    {
        int src_sz = type_kind_bytes(src);
        int dst_sz = type_kind_bytes(dst);
        if (src_sz == dst_sz) return;
        if (dst_sz == 8) {
            fprintf(cg->output, "    movsxd rax, eax\n");
        } else if (dst_sz == 2) {
            fprintf(cg->output, "    movsx eax, ax\n");
        } else if (dst_sz == 1) {
            fprintf(cg->output, "    movsx eax, al\n");
        }
        /* dst_sz == 4 and src_sz == 8: low 32 bits of rax are already in
         * eax, so no explicit instruction is needed. */
    }
}

/*
 * Stage 63: normalize the value in eax/rax to 0 or 1 for _Bool storage.
 * Any nonzero value becomes 1; zero stays 0. `is_long_value` selects
 * whether to test the full rax (1) or just eax (0).
 */
static void emit_bool_normalize(CodeGen *cg, int is_long_value) {
    if (is_long_value) {
        fprintf(cg->output, "    test rax, rax\n");
    } else {
        fprintf(cg->output, "    test eax, eax\n");
    }
    fprintf(cg->output, "    setne al\n");
    fprintf(cg->output, "    movzx eax, al\n");
}

/*
 * Stage 12-06: the integer literal `0` is the C null pointer constant.
 * The lexer drops any L/l suffix from the value text, so a value
 * string of "0" matches both `0` and `0L`.
 */
static int is_null_pointer_constant(ASTNode *node) {
    return node && node->type == AST_INT_LITERAL &&
           strcmp(node->value, "0") == 0;
}

/* Stage 132: any integer literal (zero or non-zero) is an integer constant. */
static int is_integer_constant(ASTNode *node) {
    return node && node->type == AST_INT_LITERAL;
}

/*
 * Stage 12-04: two pointer Types are compatible only when their full
 * chains agree on every level — same kind at each step, same integer
 * base. Mismatched bases (e.g. `int *` vs `char *`) are rejected.
 */
static int pointer_types_equal(Type *a, Type *b) {
    while (a && b) {
        if (a->kind != b->kind) return 0;
        if (a->kind != TYPE_POINTER) return 1;
        a = a->base;
        b = b->base;
    }
    return a == b;
}

/* Stage 38: true when `t` is exactly `void *` (one pointer level over void). */
static int is_void_ptr(Type *t) {
    return t && t->kind == TYPE_POINTER && t->base && t->base->kind == TYPE_VOID;
}

/*
 * Stage 38: pointer assignment compatibility. `void *` is assignable
 * to/from any object pointer type (non-function pointer). Delegates to
 * pointer_types_equal for all other cases.
 */
static int pointer_types_assignable(Type *dst, Type *src) {
    if (!dst || dst->kind != TYPE_POINTER) return 0;
    if (!src || src->kind != TYPE_POINTER) return 0;
    /* void* <-> function pointer is not allowed */
    if (dst->base && dst->base->kind == TYPE_FUNCTION) return pointer_types_equal(dst, src);
    if (src->base && src->base->kind == TYPE_FUNCTION) return pointer_types_equal(dst, src);
    if (is_void_ptr(dst) || is_void_ptr(src)) return 1;
    return pointer_types_equal(dst, src);
}

/*
 * Stage 25-02: deep equality check for two function-pointer types.
 * Both a and b must be TYPE_POINTER → TYPE_FUNCTION chains.
 * Compares return type kind, parameter count, and each parameter kind.
 */
static int func_ptr_types_equal_cg(Type *a, Type *b) {
    if (!a || !b) return a == b;
    if (a->kind != TYPE_POINTER || b->kind != TYPE_POINTER) return 0;
    Type *fa = a->base, *fb = b->base;
    if (!fa || !fb || fa->kind != TYPE_FUNCTION || fb->kind != TYPE_FUNCTION)
        return 0;
    if (!fa->base || !fb->base || fa->base->kind != fb->base->kind) return 0;
    if (fa->param_count != fb->param_count) return 0;
    for (int i = 0; i < fa->param_count; i++) {
        if (!fa->params[i] || !fb->params[i]) return 0;
        if (fa->params[i]->kind != fb->params[i]->kind) return 0;
    }
    return 1;
}

/* Stage 25-02: map a TypeKind to its singleton Type*. */
static Type *type_from_kind(TypeKind kind) {
    switch (kind) {
    case TYPE_VOID:               return type_void();
    case TYPE_CHAR:               return type_char();
    case TYPE_SHORT:              return type_short();
    case TYPE_LONG:               return type_long();
    case TYPE_LONG_LONG:          return type_long_long();
    case TYPE_UNSIGNED_LONG_LONG: return type_unsigned_long_long();
    case TYPE_INT:
    default:                      return type_int();
    }
}

/*
 * Stage 25-02: build a TYPE_POINTER → TYPE_FUNCTION type chain from an
 * AST_FUNCTION_DECL node. The result represents the function's type as a
 * function pointer so it can be compared against the LHS of an assignment.
 */
static Type *build_func_designator_type(ASTNode *func_decl) {
    Type *return_type = (func_decl->decl_type == TYPE_POINTER && func_decl->full_type)
                        ? func_decl->full_type
                        : type_from_kind(func_decl->decl_type);
    Type *param_types[FUNC_TYPE_MAX_PARAMS];
    int param_count = 0;
    for (int i = 0; i < func_decl->child_count && param_count < FUNC_TYPE_MAX_PARAMS; i++) {
        ASTNode *child = func_decl->children[i];
        if (child->type == AST_PARAM) {
            param_types[param_count++] =
                (child->decl_type == TYPE_POINTER && child->full_type)
                ? child->full_type
                : type_from_kind(child->decl_type);
        }
    }
    return type_pointer(type_function(return_type, param_count, param_types));
}

/*
 * Look up a function's AST_FUNCTION_DECL node by name in the current
 * translation unit so call sites can see the callee's declared
 * parameter types for argument conversion. If multiple declarations
 * exist (forward declaration plus definition), the first is
 * returned — the parser enforces that their signatures match.
 */
static ASTNode *codegen_find_function_decl(CodeGen *cg, const char *name) {
    if (!cg->tu_root) return NULL;
    for (int i = 0; i < cg->tu_root->child_count; i++) {
        ASTNode *c = cg->tu_root->children[i];
        if (c->type == AST_FUNCTION_DECL && strcmp(c->value, name) == 0) {
            return c;
        }
    }
    return NULL;
}

/*
 * Emit a size-appropriate load of a local into rax/eax.
 * For signed small types, sign-extend; for unsigned small types, zero-extend.
 * int loads into eax (zero-extends rax implicitly in x86-64); long loads rax.
 */
static void emit_load_local(CodeGen *cg, int offset, int size, int is_unsigned) {
    switch (size) {
    case 1:
        if (is_unsigned)
            fprintf(cg->output, "    movzx eax, byte [rbp - %d]\n", offset);
        else
            fprintf(cg->output, "    movsx eax, byte [rbp - %d]\n", offset);
        break;
    case 2:
        if (is_unsigned)
            fprintf(cg->output, "    movzx eax, word [rbp - %d]\n", offset);
        else
            fprintf(cg->output, "    movsx eax, word [rbp - %d]\n", offset);
        break;
    case 8: fprintf(cg->output, "    mov rax, [rbp - %d]\n", offset); break;
    case 4:
    default:
        fprintf(cg->output, "    mov eax, [rbp - %d]\n", offset);
        break;
    }
}

/*
 * Store the current value into a local, truncating to the local's
 * storage size. `src_is_long` tells the helper whether the value is
 * already in the full rax (src_is_long=1) or only in eax as a 32-bit
 * value (src_is_long=0). For an 8-byte destination with a 32-bit signed
 * source the value is sign-extended via movsxd. For an unsigned 32-bit
 * source pass src_is_long=1 — x86-64 32-bit writes already zero-extend.
 */
static void emit_store_local(CodeGen *cg, int offset, int size, int src_is_long) {
    switch (size) {
    case 1: fprintf(cg->output, "    mov [rbp - %d], al\n", offset); break;
    case 2: fprintf(cg->output, "    mov [rbp - %d], ax\n", offset); break;
    case 8:
        if (!src_is_long) {
            fprintf(cg->output, "    movsxd rax, eax\n");
        }
        fprintf(cg->output, "    mov [rbp - %d], rax\n", offset);
        break;
    case 4:
    default:
        fprintf(cg->output, "    mov [rbp - %d], eax\n", offset);
        break;
    }
}

void codegen_init(CodeGen *cg, FILE *output) {
    cg->output = output;
    cg->label_count = 0;
    vec_init(&cg->locals, sizeof(LocalVar));
    vec_init(&cg->globals, sizeof(GlobalVar));
    cg->stack_offset = 0;
    cg->scope_start = 0;
    cg->push_depth = 0;
    cg->has_frame = 0;
    vec_init(&cg->break_stack, sizeof(BreakFrame));
    cg->break_depth = 0;
    vec_init(&cg->switch_stack, sizeof(SwitchCtx));
    cg->switch_depth = 0;
    vec_init(&cg->user_labels, sizeof(const char *));
    cg->current_func = NULL;
    cg->current_return_type = TYPE_INT;
    cg->current_return_full_type = NULL;
    cg->tu_root = NULL;
    vec_init(&cg->string_pool, sizeof(ASTNode *));
    vec_init(&cg->fp_literals, sizeof(FpLiteral));
    cg->fp_sign_mask_f32_emitted = 0;
    cg->fp_sign_mask_f64_emitted = 0;
    cg->fp_one_f64_emitted = 0;
    cg->fp_one_f32_emitted = 0;
    cg->warnings_are_errors = 0;
    vec_init(&cg->local_statics, sizeof(LocalStaticVar));
    cg->variadic_reg_save_offset = 0;
    cg->variadic_named_gp_params = 0;
    cg->variadic_named_xmm_params = 0;
    cg->variadic_named_stack_params = 0;
    cg->current_sret_offset = 0;
    cg->struct_ret_scratch_base = 0;
    cg->struct_ret_scratch_cursor = 0;
    cg->compound_literal_count = 0;
    vec_init(&cg->owned_strings, sizeof(char *));
    cg->emit_debug      = 0;
    cg->debug_last_file = NULL;
    cg->debug_last_line = 0;
    cg->target_macho    = 0;
}

/* Stage 96: strdup `s` into codegen-owned storage and return it.
 * All strings routed through this helper are freed by codegen_free. */
static const char *codegen_intern(CodeGen *cg, const char *s) {
    char *copy = util_strdup(s);
    vec_push(&cg->owned_strings, &copy);
    return copy;
}

/* Stage 96: release all heap storage owned by the code generator. */
void codegen_free(CodeGen *cg) {
    size_t i;
    for (i = 0; i < cg->owned_strings.len; i++) {
        char **pp = (char **)vec_get(&cg->owned_strings, i);
        char *s = *pp;
        free(s);
    }
    vec_free(&cg->owned_strings);
    vec_free(&cg->locals);
    vec_free(&cg->globals);
    vec_free(&cg->break_stack);
    vec_free(&cg->switch_stack);
    vec_free(&cg->user_labels);
    vec_free(&cg->string_pool);
    vec_free(&cg->fp_literals);
    vec_free(&cg->local_statics);
}

/* Stage 109: intern a float/double literal text into the FP literal pool.
 * Deduplicates by raw text (including suffix). Returns the Lfc<N> label index. */
static int codegen_intern_fp_literal(CodeGen *cg, const char *raw_text, TypeKind kind) {
    size_t i;
    for (i = 0; i < cg->fp_literals.len; i++) {
        FpLiteral *fl = (FpLiteral *)vec_get(&cg->fp_literals, i);
        if (strcmp(fl->raw_text, raw_text) == 0)
            return fl->label;
    }
    FpLiteral newfl;
    newfl.raw_text  = raw_text;
    newfl.label     = (int)cg->fp_literals.len;
    newfl.is_double = (kind == TYPE_DOUBLE);
    vec_push(&cg->fp_literals, &newfl);
    return newfl.label;
}

/* Stage 109: load an FP local (stack-based) into xmm0. */
static void emit_load_fp_local(CodeGen *cg, int offset, TypeKind kind) {
    if (kind == TYPE_FLOAT)
        fprintf(cg->output, "    movss xmm0, [rbp - %d]\n", offset);
    else
        fprintf(cg->output, "    movsd xmm0, [rbp - %d]\n", offset);
}

/* Stage 109: store xmm0 into an FP local. */
static void emit_store_fp_local(CodeGen *cg, int offset, TypeKind kind) {
    if (kind == TYPE_FLOAT)
        fprintf(cg->output, "    movss [rbp - %d], xmm0\n", offset);
    else
        fprintf(cg->output, "    movsd [rbp - %d], xmm0\n", offset);
}

/* Stage 180: on Mach-O, a data object declared `extern` may live in a
 * shared library (e.g. libSystem's __stdoutp), which a direct RIP-relative
 * reference cannot reach — ld rejects it ("does not have address").  Such
 * objects are accessed through their GOT entry instead.  Internal labels
 * (empty prefix) and ELF output are never affected. */
static int global_via_got(CodeGen *cg, const char *pfx, const char *name) {
    GlobalVar *gv;
    if (!cg->target_macho || pfx[0] == '\0') return 0;
    gv = codegen_find_global(cg, name);
    return gv != NULL && gv->is_extern;
}

/* Stage 180: prepare a memory operand "[<rel><pfx><name>]" for a global.
 * Normally returns "rel " and leaves pfx/name alone.  For a GOT-accessed
 * object, loads its address into r11 and rewrites the operand to "[r11]". */
static const char *global_rel_or_got(CodeGen *cg, const char **pfx,
                                     const char **name) {
    if (!global_via_got(cg, *pfx, *name)) return "rel ";
    fprintf(cg->output, "    mov r11, [rel %s%s wrt ..gotpcrel]\n", *pfx, *name);
    *pfx = "";
    *name = "r11";
    return "";
}

/* Stage 180: rax = address of global `gv` plus `offset`. */
static void emit_global_addr(CodeGen *cg, GlobalVar *gv, int offset) {
    if (global_via_got(cg, sp(cg), gv->name)) {
        fprintf(cg->output, "    mov rax, [rel %s%s wrt ..gotpcrel]\n", sp(cg), gv->name);
        if (offset != 0)
            fprintf(cg->output, "    add rax, %d\n", offset);
    } else if (offset != 0) {
        fprintf(cg->output, "    lea rax, [rel %s%s + %d]\n", sp(cg), gv->name, offset);
    } else {
        fprintf(cg->output, "    lea rax, [rel %s%s]\n", sp(cg), gv->name);
    }
}

/* Stage 109: load an FP global (RIP-relative) into xmm0. */
static void emit_load_fp_global(CodeGen *cg, const char *pfx, const char *name, TypeKind kind) {
    const char *rel = global_rel_or_got(cg, &pfx, &name);
    if (kind == TYPE_FLOAT)
        fprintf(cg->output, "    movss xmm0, [%s%s%s]\n", rel, pfx, name);
    else
        fprintf(cg->output, "    movsd xmm0, [%s%s%s]\n", rel, pfx, name);
}

/* Stage 109: store xmm0 into an FP global (RIP-relative). */
static void emit_store_fp_global(CodeGen *cg, const char *pfx, const char *name, TypeKind kind) {
    const char *rel = global_rel_or_got(cg, &pfx, &name);
    if (kind == TYPE_FLOAT)
        fprintf(cg->output, "    movss [%s%s%s], xmm0\n", rel, pfx, name);
    else
        fprintf(cg->output, "    movsd [%s%s%s], xmm0\n", rel, pfx, name);
}

/* Stage 109/110: coerce the value currently in xmm0 (if src is FP) or rax (if
 * src is integer) to the destination FP type.  Called at every FP assignment
 * and initializer site so the store instruction always finds the correct value
 * in xmm0. */
static void emit_fp_widen_if_needed(CodeGen *cg, TypeKind src, TypeKind dst) {
    if (src == dst) return;
    if (!type_is_fp(src) && type_is_fp(dst)) {
        /* int/long in rax → float/double in xmm0 */
        if (dst == TYPE_FLOAT)
            fprintf(cg->output, "    cvtsi2ss xmm0, rax\n");
        else
            fprintf(cg->output, "    cvtsi2sd xmm0, rax\n");
        return;
    }
    if (src == TYPE_FLOAT && dst == TYPE_DOUBLE)
        fprintf(cg->output, "    cvtss2sd xmm0, xmm0\n");
    if (src == TYPE_DOUBLE && dst == TYPE_FLOAT)
        fprintf(cg->output, "    cvtsd2ss xmm0, xmm0\n");
}

/* Stage 111: convert xmm0 (FP value) to 0/1 in rax.
 * NaN is treated as true (non-zero) per ClaudeC99 boolean policy. */
static void emit_fp_bool_to_rax(CodeGen *cg, TypeKind kind) {
    int use_double = (kind == TYPE_DOUBLE);
    if (use_double) {
        fprintf(cg->output, "    xorpd xmm1, xmm1\n");
        fprintf(cg->output, "    ucomisd xmm0, xmm1\n");
    } else {
        fprintf(cg->output, "    xorps xmm1, xmm1\n");
        fprintf(cg->output, "    ucomiss xmm0, xmm1\n");
    }
    fprintf(cg->output, "    setne al\n");
    fprintf(cg->output, "    setp cl\n");
    fprintf(cg->output, "    or al, cl\n");
    fprintf(cg->output, "    movzx rax, al\n");
}

/* Stage 66/70-03: warn with a variable name embedded.
 * Position is omitted (codegen has no token info); g_warnings_are_errors
 * is checked inside compile_warning_at. */
static void codegen_warn_const_discard(CodeGen *cg, const char *prefix,
                                        const char *varname) {
    (void)cg; /* warnings_are_errors now routed through g_warnings_are_errors */
    compile_warning_at(NULL, 0, 0,
        "warning: %s '%s' discards 'const' qualifier from pointer target type\n",
        prefix, varname);
}

/*
 * Walk a function body collecting every AST_LABEL_STATEMENT node's
 * name into the per-function user-label table. Duplicate labels
 * within the same function are rejected here; `goto` resolution
 * against the completed table happens during emission.
 */
static void collect_user_labels(CodeGen *cg, ASTNode *node) {
    if (!node) return;
    if (node->type == AST_LABEL_STATEMENT) {
        for (int i = 0; i < (int)cg->user_labels.len; i++) {
            const char **pp = (const char **)vec_get(&cg->user_labels, (size_t)i);
            const char *s = *pp;
            if (strcmp(s, node->value) == 0) {
                compile_error( "error: duplicate label '%s' in function '%s'\n",
                        node->value, cg->current_func);
            }
        }
        vec_push(&cg->user_labels, &node->value);
    }
    for (int i = 0; i < node->child_count; i++) {
        collect_user_labels(cg, node->children[i]);
    }
}

static int user_label_defined(CodeGen *cg, const char *name) {
    for (int i = 0; i < (int)cg->user_labels.len; i++) {
        const char **pp = (const char **)vec_get(&cg->user_labels, (size_t)i);
        const char *s = *pp;
        if (strcmp(s, name) == 0) return 1;
    }
    return 0;
}

/*
 * Walk the subtree of a switch body, collecting every AST_CASE_SECTION
 * and AST_DEFAULT_SECTION node pointer into `ctx` and assigning each a
 * fresh label. Descent stops at nested AST_SWITCH_STATEMENT nodes
 * because labels inside a nested switch belong to that inner switch.
 * A case node's case-value child (children[0]) is not descended into.
 */
static void collect_switch_labels(CodeGen *cg, ASTNode *node, SwitchCtx *ctx) {
    if (!node) return;
    if (node->type == AST_CASE_SECTION) {
        SwitchLabel entry;
        entry.node = node;
        entry.label = cg->label_count++;
        vec_push(&ctx->entries, &entry);
        if (node->child_count > 1) {
            collect_switch_labels(cg, node->children[1], ctx);
        }
        return;
    }
    if (node->type == AST_DEFAULT_SECTION) {
        int lbl = cg->label_count++;
        SwitchLabel entry;
        entry.node = node;
        entry.label = lbl;
        vec_push(&ctx->entries, &entry);
        ctx->default_label = lbl;
        if (node->child_count > 0) {
            collect_switch_labels(cg, node->children[0], ctx);
        }
        return;
    }
    if (node->type == AST_SWITCH_STATEMENT) {
        return; /* nested switch — its labels belong to it */
    }
    for (int i = 0; i < node->child_count; i++) {
        collect_switch_labels(cg, node->children[i], ctx);
    }
}

static int switch_lookup_label(SwitchCtx *ctx, ASTNode *node) {
    for (int i = 0; i < (int)ctx->entries.len; i++) {
        SwitchLabel *e = (SwitchLabel *)vec_get(&ctx->entries, i);
        if (e->node == node) return e->label;
    }
    return -1;
}

static LocalVar *codegen_find_var(CodeGen *cg, const char *name) {
    /* Walk backward so the innermost (most recently declared) shadow wins. */
    for (int i = (int)cg->locals.len - 1; i >= 0; i--) {
        LocalVar *lv = (LocalVar *)vec_get(&cg->locals, (size_t)i);
        if (strcmp(lv->name, name) == 0)
            return lv;
    }
    return NULL;
}

/*
 * Allocate a local of `size` bytes with `align`-byte natural
 * alignment. Stack grows down from rbp, so the variable's
 * rbp-relative offset is advanced by `size` and then aligned up to a
 * multiple of `align`.
 *
 * Stage 12-02: also records the declared kind and (for pointers) the
 * full Type chain so address-of and dereference codegen can recover
 * the pointed-to type.
 *
 * Stage 13-01: split alignment from size so array locals (whose total
 * size is element_size * length and is not a power of two in general)
 * align to the element's natural alignment instead of their total
 * byte count.
 */
static int codegen_add_var(CodeGen *cg, const char *name, int size, int align,
                           TypeKind kind, Type *full_type) {
    cg->stack_offset += size;
    cg->stack_offset = (cg->stack_offset + align - 1) & ~(align - 1);
    LocalVar new_lv;
    new_lv.name = name;
    new_lv.offset = cg->stack_offset;
    new_lv.size = size;
    new_lv.kind = kind;
    new_lv.full_type = full_type;
    new_lv.is_const = 0;
    new_lv.is_unsigned = 0;
    /* Stage 91-01: clear is_static so a slot reused from a prior function's
     * block-scope static local is not misread as static (&var / member access
     * consult this flag). Static locals are registered via a separate path. */
    new_lv.is_static = 0;
    new_lv.static_label = NULL;
    new_lv.is_register = 0;
    vec_push(&cg->locals, &new_lv);
    return cg->stack_offset;
}

/*
 * Stage 12-02: recover a `Type *` for a local. For pointer locals
 * `full_type` is the pointer chain head; for integer locals we
 * synthesize the corresponding singleton.
 */
static Type *local_var_type(LocalVar *lv) {
    if (lv->full_type) return lv->full_type;
    Type *t;
    switch (lv->kind) {
    case TYPE_CHAR:               t = type_char(); break;
    case TYPE_SHORT:              t = type_short(); break;
    case TYPE_LONG:               t = type_long(); break;
    case TYPE_LONG_LONG:          t = type_long_long(); break;
    case TYPE_UNSIGNED_LONG_LONG: t = type_unsigned_long_long(); break;
    case TYPE_STRUCT:             return lv->full_type; /* always set for struct/union locals */
    case TYPE_UNION:              return lv->full_type;
    case TYPE_INT:
    default:                      t = type_int(); break;
    }
    /* Stage 66: const int x → &x yields const int*; return a const copy. */
    if (lv->is_const) t = type_const_copy(t);
    return t;
}

/* Stage 22-01: global variable helpers. */
static GlobalVar *codegen_find_global(CodeGen *cg, const char *name) {
    for (int i = 0; i < (int)cg->globals.len; i++) {
        GlobalVar *gv = (GlobalVar *)vec_get(&cg->globals, (size_t)i);
        if (strcmp(gv->name, name) == 0)
            return gv;
    }
    return NULL;
}

static Type *global_var_type(GlobalVar *gv) {
    if (gv->full_type) return gv->full_type;
    Type *t;
    switch (gv->kind) {
    case TYPE_CHAR:               t = type_char(); break;
    case TYPE_SHORT:              t = type_short(); break;
    case TYPE_LONG:               t = type_long(); break;
    case TYPE_LONG_LONG:          t = type_long_long(); break;
    case TYPE_UNSIGNED_LONG_LONG: t = type_unsigned_long_long(); break;
    case TYPE_INT:
    default:                      t = type_int(); break;
    }
    /* Stage 66: const global x → &x yields const T*; return a const copy. */
    if (gv->is_const) t = type_const_copy(t);
    return t;
}

/* Stage 91: recover a Type * for a struct/union field, mirroring
 * local_var_type / global_var_type for the StructField descriptor. */
static Type *struct_field_type(StructField *f) {
    if (f->full_type) return f->full_type;
    switch (f->kind) {
    case TYPE_CHAR:               return type_char();
    case TYPE_SHORT:              return type_short();
    case TYPE_LONG:               return type_long();
    case TYPE_LONG_LONG:          return type_long_long();
    case TYPE_UNSIGNED_LONG_LONG: return type_unsigned_long_long();
    case TYPE_INT:
    default:                      return type_int();
    }
}

static void emit_load_global(CodeGen *cg, const char *pfx, const char *name, int size, int is_unsigned) {
    const char *rel = global_rel_or_got(cg, &pfx, &name);
    switch (size) {
    case 1:
        if (is_unsigned)
            fprintf(cg->output, "    movzx eax, byte [%s%s%s]\n", rel, pfx, name);
        else
            fprintf(cg->output, "    movsx eax, byte [%s%s%s]\n", rel, pfx, name);
        break;
    case 2:
        if (is_unsigned)
            fprintf(cg->output, "    movzx eax, word [%s%s%s]\n", rel, pfx, name);
        else
            fprintf(cg->output, "    movsx eax, word [%s%s%s]\n", rel, pfx, name);
        break;
    case 8: fprintf(cg->output, "    mov rax, [%s%s%s]\n", rel, pfx, name); break;
    case 4:
    default:
        fprintf(cg->output, "    mov eax, [%s%s%s]\n", rel, pfx, name);
        break;
    }
}

static void emit_store_global(CodeGen *cg, const char *pfx, const char *name, int size,
                              int src_is_long) {
    const char *rel = global_rel_or_got(cg, &pfx, &name);
    switch (size) {
    case 1: fprintf(cg->output, "    mov [%s%s%s], al\n", rel, pfx, name); break;
    case 2: fprintf(cg->output, "    mov [%s%s%s], ax\n", rel, pfx, name); break;
    case 8:
        /* src_is_long=1 for both 64-bit values and unsigned 32-bit values
         * (x86-64 zero-extends 32-bit writes automatically). */
        if (!src_is_long)
            fprintf(cg->output, "    movsxd rax, eax\n");
        fprintf(cg->output, "    mov [%s%s%s], rax\n", rel, pfx, name);
        break;
    case 4:
    default:
        fprintf(cg->output, "    mov [%s%s%s], eax\n", rel, pfx, name);
        break;
    }
}

/* Defect 3: integer ++/-- step on a named variable.  An 8-byte variable
 * (long / long long) is stepped in 64 bits; narrower ones in 32 bits. */
static void emit_int_step(CodeGen *cg, const char *op, int is_long) {
    int inc = strcmp(op, "++") == 0;
    if (is_long)
        fprintf(cg->output, "    %s rax, 1\n", inc ? "add" : "sub");
    else
        fprintf(cg->output, "    %s eax, 1\n", inc ? "add" : "sub");
}

static void codegen_expression(CodeGen *cg, ASTNode *node);

/* Stage 86: record the source position of the node currently being compiled
 * so a subsequent plain compile_error() can prefix file:line:col. Called at
 * the entry of the codegen dispatchers and from anywhere with a more precise
 * node in hand; the most recently marked position wins, which is the deepest
 * node reached before an error fires. Nodes without position (src_line == 0,
 * e.g. compiler-synthesised nodes) are ignored so the nearest known position
 * is retained. */
static void cg_mark(const ASTNode *node) {
    if (node && node->src_line > 0) {
        g_error_src_file = node->src_file;
        g_error_src_line = node->src_line;
        g_error_src_col  = node->src_col;
    }
}

/* Stage 169: emit a NASM %line directive when debug mode is active.
 * Deduplicates consecutive identical positions. */
static void emit_debug_line(CodeGen *cg, const char *src_file, int src_line) {
    if (!cg->emit_debug) return;
    if (src_line <= 0 || src_file == NULL) return;
    if (src_line == cg->debug_last_line &&
        cg->debug_last_file != NULL &&
        strcmp(src_file, cg->debug_last_file) == 0) return;
    fprintf(cg->output, "%%line %d+0 \"%s\"\n", src_line, src_file);
    cg->debug_last_line = src_line;
    cg->debug_last_file = src_file;
}

/* Stage 78: forward declarations needed because emit_array_index_addr calls
 * emit_member_addr / emit_arrow_addr which are defined later in the file. */
static StructField *find_struct_field(Type *st, const char *name);
static StructField *emit_member_addr(CodeGen *cg, ASTNode *node);
static StructField *emit_arrow_addr(CodeGen *cg, ASTNode *node);
/* Stage 98: forward declaration — emit_local_struct_init is defined after
 * codegen_expression but called from the compound literal case within it. */
static void emit_local_struct_init(CodeGen *cg, Type *st, int base_offset,
                                   ASTNode *list);
/* Stage 114: forward declaration — emit_local_array_init recursively
 * initializes a sub-array slot from a brace list. */
static void emit_local_array_init(CodeGen *cg, Type *arr_type, int base_offset,
                                  ASTNode *list);

/*
 * Stage 86: return the element Type* of a subscript expression without
 * emitting any code. Used by sizeof(expr[i]) to compute the element size.
 * Returns NULL if the element type cannot be statically determined.
 *
 * For a 2-D array A[M][N]: sizeof(A[i]) == N*sizeof(element) == element_array->size.
 * For a 1-D array A[N]:    sizeof(A[i]) == sizeof(element).
 */
static Type *get_subscript_element_type(CodeGen *cg, ASTNode *index_node) {
    ASTNode *base = index_node->children[0];

    if (base->type == AST_VAR_REF) {
        LocalVar *lv = codegen_find_var(cg, base->value);
        if (lv && (lv->kind == TYPE_ARRAY || lv->kind == TYPE_POINTER) &&
            lv->full_type && lv->full_type->base)
            return lv->full_type->base;
        GlobalVar *gv = lv ? NULL : codegen_find_global(cg, base->value);
        if (gv && (gv->kind == TYPE_ARRAY || gv->kind == TYPE_POINTER) &&
            gv->full_type && gv->full_type->base)
            return gv->full_type->base;
        return NULL;
    }

    if (base->type == AST_MEMBER_ACCESS) {
        /* base->value = field name, base->children[0] = struct variable */
        ASTNode *obj = base->children[0];
        Type *st_type = NULL;
        if (obj->type == AST_VAR_REF) {
            LocalVar *lv = codegen_find_var(cg, obj->value);
            if (lv && (lv->kind == TYPE_STRUCT || lv->kind == TYPE_UNION) && lv->full_type)
                st_type = lv->full_type;
            if (!lv) {
                GlobalVar *gv = codegen_find_global(cg, obj->value);
                if (gv && (gv->kind == TYPE_STRUCT || gv->kind == TYPE_UNION) && gv->full_type)
                    st_type = gv->full_type;
            }
        }
        if (st_type) {
            StructField *f = find_struct_field(st_type, base->value);
            if (f && f->kind == TYPE_ARRAY && f->full_type && f->full_type->base)
                return f->full_type->base;
        }
        return NULL;
    }

    if (base->type == AST_ARROW_ACCESS) {
        /* base->value = field name, base->children[0] = pointer variable */
        ASTNode *obj = base->children[0];
        Type *pt = NULL;
        if (obj->type == AST_VAR_REF) {
            LocalVar *lv = codegen_find_var(cg, obj->value);
            if (lv && lv->kind == TYPE_POINTER && lv->full_type && lv->full_type->base)
                pt = lv->full_type->base;
            if (!lv) {
                GlobalVar *gv = codegen_find_global(cg, obj->value);
                if (gv && gv->kind == TYPE_POINTER && gv->full_type && gv->full_type->base)
                    pt = gv->full_type->base;
            }
        }
        if (pt && (pt->kind == TYPE_STRUCT || pt->kind == TYPE_UNION)) {
            StructField *f = find_struct_field(pt, base->value);
            if (f && f->kind == TYPE_ARRAY && f->full_type && f->full_type->base)
                return f->full_type->base;
        }
        return NULL;
    }

    if (base->type == AST_ARRAY_INDEX) {
        /* Nested subscript: element type of the inner subscript is an array; its
         * element is the type at this level. */
        Type *inner = get_subscript_element_type(cg, base);
        if (inner && inner->kind == TYPE_ARRAY && inner->base)
            return inner->base;
        return inner; /* scalar — pass through for simple cases */
    }

    return NULL;
}

/*
 * Stage 82-05: walk a chain of AST_MEMBER_ACCESS nodes to the root
 * AST_VAR_REF and return 1 if the variable is const-qualified.
 * Used to reject assignment to any member of a const struct/union object.
 */
static int member_base_is_const(CodeGen *cg, ASTNode *node) {
    if (!node) return 0;
    if (node->type == AST_VAR_REF) {
        LocalVar *lv = codegen_find_var(cg, node->value);
        if (lv) return lv->is_const;
        GlobalVar *gv = codegen_find_global(cg, node->value);
        return gv ? gv->is_const : 0;
    }
    if (node->type == AST_MEMBER_ACCESS && node->child_count > 0)
        return member_base_is_const(cg, node->children[0]);
    return 0;
}

/*
 * Emit code to compute the address of an array/pointer subscript
 * `b[i]` into rax. Returns the element Type so the caller can pick
 * the matching load/store width. The base must be an identifier
 * referring to either an array local (Stage 13-02) or a pointer local
 * (Stage 13-03 — needed once a pointer parameter can receive a
 * decayed array). For an array the slot's address is the base; for a
 * pointer the slot's value is the base. The index expression must be
 * integer-typed; it is sign-extended to 64 bits and multiplied by
 * `sizeof(element)` before being added to the base address. The helper
 * leaves rbx clobbered.
 */
static Type *emit_array_index_addr(CodeGen *cg, ASTNode *node) {
    ASTNode *base_node = node->children[0];
    ASTNode *index_node = node->children[1];
    /* Stage 28-04: (*ptr_to_array)[idx] — base is a deref of a pointer to array.
     * Load the pointer value (the array's base address) and use the array's
     * element type for index scaling. */
    if (base_node->type == AST_DEREF) {
        ASTNode *inner = base_node->children[0];
        if (inner->type != AST_VAR_REF) {
            compile_error( "error: subscript base must be an identifier\n");
        }
        LocalVar *plv = codegen_find_var(cg, inner->value);
        if (!plv || plv->kind != TYPE_POINTER || !plv->full_type ||
            !plv->full_type->base || plv->full_type->base->kind != TYPE_ARRAY) {
            compile_error( "error: subscript base must be a pointer to array\n");
        }
        if (plv->is_static)
            fprintf(cg->output, "    mov rax, [rel %s]\n", plv->static_label);
        else
            fprintf(cg->output, "    mov rax, [rbp - %d]\n", plv->offset);
        Type *element = plv->full_type->base->base;
        int elem_size = type_size(element);
        fprintf(cg->output, "    push rax\n");
        cg->push_depth++;
        codegen_expression(cg, index_node);
        TypeKind index_kind = index_node->result_type;
        if (index_kind != TYPE_INT && index_kind != TYPE_LONG) {
            compile_error( "error: array subscript index must be an integer\n");
        }
        if (index_kind != TYPE_LONG) {
            fprintf(cg->output, "    movsxd rax, eax\n");
        }
        if (elem_size != 1) {
            fprintf(cg->output, "    imul rax, rax, %d\n", elem_size);
        }
        fprintf(cg->output, "    pop rbx\n");
        cg->push_depth--;
        fprintf(cg->output, "    add rax, rbx\n");
        return element;
    }
    /* Stage 42: nested subscript — base is itself an array-index expression.
     * Two sub-cases:
     *   - inner element is TYPE_POINTER (e.g. names[0][1] where names is char*[]):
     *     load the pointer stored at rax, then index into it.
     *   - Stage 86: inner element is TYPE_ARRAY (e.g. A[i][j] where A is int[M][N]):
     *     rax already holds the address of the sub-array row; index directly. */
    if (base_node->type == AST_ARRAY_INDEX) {
        Type *inner_element = emit_array_index_addr(cg, base_node);
        Type *element;
        if (inner_element->kind == TYPE_POINTER) {
            element = inner_element->base;
            if (element->kind == TYPE_VOID) {
                compile_error( "error: cannot subscript void pointer\n");
            }
            fprintf(cg->output, "    mov rax, [rax]\n");
        } else if (inner_element->kind == TYPE_ARRAY) {
            /* rax is the address of the inner array; use it as the base directly. */
            element = inner_element->base;
        } else {
            compile_error( "error: subscript base is not a pointer or array\n");
            return NULL;
        }
        int elem_size = type_size(element);
        fprintf(cg->output, "    push rax\n");
        cg->push_depth++;
        codegen_expression(cg, index_node);
        TypeKind index_kind = index_node->result_type;
        if (index_kind != TYPE_INT && index_kind != TYPE_LONG) {
            compile_error( "error: array subscript index must be an integer\n");
        }
        if (index_kind != TYPE_LONG) {
            fprintf(cg->output, "    movsxd rax, eax\n");
        }
        if (elem_size != 1) {
            fprintf(cg->output, "    imul rax, rax, %d\n", elem_size);
        }
        fprintf(cg->output, "    pop rbx\n");
        cg->push_depth--;
        fprintf(cg->output, "    add rax, rbx\n");
        return element;
    }
    /* Stage 78: member access (.) as subscript base — e.g. n.values[i].
     * emit_member_addr leaves the field's address in rax.  For an array
     * field that address is the base of the array; for a pointer field we
     * must load the pointer value from that address first. */
    if (base_node->type == AST_MEMBER_ACCESS) {
        StructField *f = emit_member_addr(cg, base_node);
        Type *element;
        if (f->kind == TYPE_ARRAY && f->full_type && f->full_type->base) {
            element = f->full_type->base;
        } else if (f->kind == TYPE_POINTER && f->full_type && f->full_type->base) {
            element = f->full_type->base;
            fprintf(cg->output, "    mov rax, [rax]\n");
        } else {
            compile_error("error: subscript applied to member '%s' which is not an array or pointer\n",
                    base_node->value);
        }
        int elem_size = type_size(element);
        fprintf(cg->output, "    push rax\n");
        cg->push_depth++;
        codegen_expression(cg, index_node);
        TypeKind index_kind = index_node->result_type;
        if (index_kind != TYPE_INT && index_kind != TYPE_LONG) {
            compile_error("error: array subscript index must be an integer\n");
        }
        if (index_kind != TYPE_LONG) {
            fprintf(cg->output, "    movsxd rax, eax\n");
        }
        if (elem_size != 1) {
            fprintf(cg->output, "    imul rax, rax, %d\n", elem_size);
        }
        fprintf(cg->output, "    pop rbx\n");
        cg->push_depth--;
        fprintf(cg->output, "    add rax, rbx\n");
        return element;
    }
    /* Stage 78: arrow access (->) as subscript base — e.g. p->values[i].
     * emit_arrow_addr leaves the field's address in rax.  Same array/pointer
     * dispatch as the member-access case above. */
    if (base_node->type == AST_ARROW_ACCESS) {
        StructField *f = emit_arrow_addr(cg, base_node);
        Type *element;
        if (f->kind == TYPE_ARRAY && f->full_type && f->full_type->base) {
            element = f->full_type->base;
        } else if (f->kind == TYPE_POINTER && f->full_type && f->full_type->base) {
            element = f->full_type->base;
            fprintf(cg->output, "    mov rax, [rax]\n");
        } else {
            compile_error("error: subscript applied to member '%s' which is not an array or pointer\n",
                    base_node->value);
        }
        int elem_size = type_size(element);
        fprintf(cg->output, "    push rax\n");
        cg->push_depth++;
        codegen_expression(cg, index_node);
        TypeKind index_kind = index_node->result_type;
        if (index_kind != TYPE_INT && index_kind != TYPE_LONG) {
            compile_error("error: array subscript index must be an integer\n");
        }
        if (index_kind != TYPE_LONG) {
            fprintf(cg->output, "    movsxd rax, eax\n");
        }
        if (elem_size != 1) {
            fprintf(cg->output, "    imul rax, rax, %d\n", elem_size);
        }
        fprintf(cg->output, "    pop rbx\n");
        cg->push_depth--;
        fprintf(cg->output, "    add rax, rbx\n");
        return element;
    }
    /* Stage 98: array compound literal as subscript base.
     * codegen_expression leaves rax = base address and sets full_type = ptr-to-elem. */
    if (base_node->type == AST_COMPOUND_LITERAL) {
        codegen_expression(cg, base_node);
        if (!base_node->full_type || base_node->full_type->kind != TYPE_POINTER ||
            !base_node->full_type->base) {
            compile_error( "error: compound literal subscript: expected pointer type\n");
            return NULL;
        }
        Type *element = base_node->full_type->base;
        int elem_size = type_size(element);
        fprintf(cg->output, "    push rax\n");
        cg->push_depth++;
        codegen_expression(cg, index_node);
        TypeKind index_kind = index_node->result_type;
        if (index_kind != TYPE_INT && index_kind != TYPE_LONG) {
            compile_error( "error: array subscript index must be an integer\n");
        }
        if (index_kind != TYPE_LONG) {
            fprintf(cg->output, "    movsxd rax, eax\n");
        }
        if (elem_size != 1) {
            fprintf(cg->output, "    imul rax, rax, %d\n", elem_size);
        }
        fprintf(cg->output, "    pop rbx\n");
        cg->push_depth--;
        fprintf(cg->output, "    add rax, rbx\n");
        return element;
    }

    /* Stage 114: string literal subscript — "abc"[2] decays to const char *. */
    if (base_node->type == AST_STRING_LITERAL) {
        codegen_expression(cg, base_node);
        Type *element = type_char();
        fprintf(cg->output, "    push rax\n");
        cg->push_depth++;
        codegen_expression(cg, index_node);
        TypeKind index_kind = index_node->result_type;
        if (index_kind != TYPE_INT && index_kind != TYPE_LONG) {
            compile_error( "error: array subscript index must be an integer\n");
        }
        if (index_kind != TYPE_LONG) {
            fprintf(cg->output, "    movsxd rax, eax\n");
        }
        fprintf(cg->output, "    pop rbx\n");
        cg->push_depth--;
        fprintf(cg->output, "    add rax, rbx\n");
        return element;
    }
    if (base_node->type != AST_VAR_REF) {
        compile_error( "error: subscript base must be an identifier\n");
    }
    LocalVar *lv = codegen_find_var(cg, base_node->value);
    GlobalVar *gv = lv ? NULL : codegen_find_global(cg, base_node->value);
    if (!lv && !gv) {
        compile_error( "error: undeclared variable '%s'\n", base_node->value);
    }
    Type *element;
    if (lv) {
        if (lv->kind == TYPE_ARRAY) {
            element = lv->full_type->base;
            if (lv->is_static)
                fprintf(cg->output, "    lea rax, [rel %s]\n", lv->static_label);
            else
                fprintf(cg->output, "    lea rax, [rbp - %d]\n", lv->offset);
        } else if (lv->kind == TYPE_POINTER) {
            element = lv->full_type->base;
            /* Stage 38: subscript on void * is not allowed. */
            if (element && element->kind == TYPE_VOID) {
                compile_error(
                        "error: cannot subscript void pointer '%s'\n",
                        base_node->value);
            }
            if (lv->is_static)
                fprintf(cg->output, "    mov rax, [rel %s]\n", lv->static_label);
            else
                fprintf(cg->output, "    mov rax, [rbp - %d]\n", lv->offset);
        } else {
            compile_error(
                    "error: subscript base '%s' is not an array or pointer\n",
                    base_node->value);
        }
    } else {
        if (gv->kind == TYPE_ARRAY) {
            element = gv->full_type->base;
            emit_global_addr(cg, gv, 0);
        } else if (gv->kind == TYPE_POINTER) {
            element = gv->full_type->base;
            /* Stage 38: subscript on void * is not allowed. */
            if (element && element->kind == TYPE_VOID) {
                compile_error(
                        "error: cannot subscript void pointer '%s'\n",
                        base_node->value);
            }
            emit_load_global(cg, sp(cg), gv->name, 8, 0);
        } else {
            compile_error(
                    "error: subscript base '%s' is not an array or pointer\n",
                    base_node->value);
        }
    }
    int elem_size = type_size(element);

    fprintf(cg->output, "    push rax\n");
    cg->push_depth++;
    codegen_expression(cg, index_node);
    TypeKind index_kind = index_node->result_type;
    if (index_kind != TYPE_INT && index_kind != TYPE_LONG) {
        compile_error( "error: array subscript index must be an integer\n");
    }
    if (index_kind != TYPE_LONG) {
        fprintf(cg->output, "    movsxd rax, eax\n");
    }
    if (elem_size != 1) {
        fprintf(cg->output, "    imul rax, rax, %d\n", elem_size);
    }
    fprintf(cg->output, "    pop rbx\n");
    cg->push_depth--;
    fprintf(cg->output, "    add rax, rbx\n");
    return element;
}

/*
 * Stage 31: look up a named field in a TYPE_STRUCT Type.
 * Returns a pointer into the Type's field table, or NULL if not found.
 */
static StructField *find_struct_field(Type *st, const char *name) {
    for (int i = 0; i < st->field_count; i++) {
        if (strcmp(st->fields[i].name, name) == 0)
            return &st->fields[i];
    }
    return NULL;
}

/*
 * Stage 31: emit the address of a struct field accessed via "." and
 * leave it in rax.  The base must be an AST_VAR_REF naming a local or
 * global struct variable.  Returns the StructField descriptor so the
 * caller knows the field's size and type.
 *
 * For a local struct at rbp-relative offset O, field at byte offset F:
 *   field address = rbp - O + F  =  rbp - (O - F)
 */
static StructField *emit_member_addr(CodeGen *cg, ASTNode *node) {
    ASTNode *base = node->children[0];
    const char *field_name = node->value;

    /* Stage 34: (*ptr).field — load pointer, add field offset. */
    if (base->type == AST_DEREF) {
        ASTNode *ptr_expr = base->children[0];
        if (ptr_expr->type != AST_VAR_REF) {
            compile_error( "error: '.' via dereference: pointer must be an identifier\n");
        }
        LocalVar *plv = codegen_find_var(cg, ptr_expr->value);
        if (!plv) {
            compile_error( "error: undeclared variable '%s'\n", ptr_expr->value);
        }
        if (plv->kind != TYPE_POINTER || !plv->full_type ||
            !plv->full_type->base || (plv->full_type->base->kind != TYPE_STRUCT &&
                                      plv->full_type->base->kind != TYPE_UNION)) {
            compile_error(
                    "error: '.' via dereference: '%s' is not a pointer to struct/union\n",
                    ptr_expr->value);
        }
        Type *st = plv->full_type->base;
        StructField *f = find_struct_field(st, field_name);
        if (!f) {
            compile_error( "error: '%s' has no member '%s'\n",
                    type_kind_name(st->kind), field_name);
        }
        if (plv->is_static)
            fprintf(cg->output, "    mov rax, [rel %s]\n", plv->static_label);
        else
            fprintf(cg->output, "    mov rax, [rbp - %d]\n", plv->offset);
        if (f->offset != 0)
            fprintf(cg->output, "    add rax, %d\n", f->offset);
        return f;
    }

    /* Stage 35: chained member access — base is itself a member access (e.g. r.origin.x). */
    if (base->type == AST_MEMBER_ACCESS) {
        StructField *inner_f = emit_member_addr(cg, base);
        if ((inner_f->kind != TYPE_STRUCT && inner_f->kind != TYPE_UNION) ||
            !inner_f->full_type) {
            compile_error( "error: '.' applied to non-struct/union member '%s'\n",
                    base->value);
        }
        StructField *f = find_struct_field(inner_f->full_type, field_name);
        if (!f) {
            compile_error( "error: '%s' has no member '%s'\n",
                    type_kind_name(inner_f->kind), field_name);
        }
        if (f->offset != 0)
            fprintf(cg->output, "    add rax, %d\n", f->offset);
        return f;
    }

    /* Stage 35: array-element member access — base is array subscript (e.g. points[0].x). */
    if (base->type == AST_ARRAY_INDEX) {
        Type *element = emit_array_index_addr(cg, base);
        if (element->kind != TYPE_STRUCT && element->kind != TYPE_UNION) {
            compile_error( "error: '.' applied to non-struct/union array element\n");
        }
        StructField *f = find_struct_field(element, field_name);
        if (!f) {
            compile_error( "error: '%s' has no member '%s'\n",
                    type_kind_name(element->kind), field_name);
        }
        if (f->offset != 0)
            fprintf(cg->output, "    add rax, %d\n", f->offset);
        return f;
    }

    /* Arrow-then-dot: base is an arrow access (e.g. parser->current.file). */
    if (base->type == AST_ARROW_ACCESS) {
        StructField *inner_f = emit_arrow_addr(cg, base);
        if ((inner_f->kind != TYPE_STRUCT && inner_f->kind != TYPE_UNION) ||
            !inner_f->full_type) {
            compile_error( "error: '.' applied to non-struct/union member '%s'\n",
                    base->value);
        }
        StructField *f = find_struct_field(inner_f->full_type, field_name);
        if (!f) {
            compile_error( "error: '%s' has no member '%s'\n",
                    type_kind_name(inner_f->kind), field_name);
        }
        if (f->offset != 0)
            fprintf(cg->output, "    add rax, %d\n", f->offset);
        return f;
    }

    /* Stage 98: compound literal — initialize it and leave address in rax,
     * then add the field offset. */
    if (base->type == AST_COMPOUND_LITERAL) {
        codegen_expression(cg, base);
        /* After codegen_expression for a struct literal, rax holds the address
         * and base->full_type is pointer-to-struct; unwrap to get struct type. */
        Type *st = (base->full_type && base->full_type->kind == TYPE_POINTER)
                   ? base->full_type->base : NULL;
        if (!st || !is_struct_or_union_kind(st->kind)) {
            compile_error( "error: '.' applied to non-struct/union compound literal\n");
        }
        StructField *f = find_struct_field(st, field_name);
        if (!f) {
            compile_error( "error: '%s' has no member '%s'\n",
                    type_kind_name(st->kind), field_name);
        }
        if (f->offset != 0)
            fprintf(cg->output, "    add rax, %d\n", f->offset);
        return f;
    }

    if (base->type != AST_VAR_REF) {
        compile_error( "error: '.' base must be an identifier\n");
    }
    LocalVar *lv = codegen_find_var(cg, base->value);
    if (lv) {
        if ((lv->kind != TYPE_STRUCT && lv->kind != TYPE_UNION) || !lv->full_type) {
            compile_error( "error: '.' applied to non-struct/union '%s'\n", base->value);
        }
        StructField *f = find_struct_field(lv->full_type, field_name);
        if (!f) {
            compile_error( "error: '%s' has no member '%s'\n",
                    type_kind_name(lv->kind), field_name);
        }
        if (lv->is_static) {
            if (f->offset != 0)
                fprintf(cg->output, "    lea rax, [rel %s + %d]\n",
                        lv->static_label, f->offset);
            else
                fprintf(cg->output, "    lea rax, [rel %s]\n", lv->static_label);
        } else {
            fprintf(cg->output, "    lea rax, [rbp - %d]\n", lv->offset - f->offset);
        }
        return f;
    }
    /* Stage 44: fall back to global struct/union variable. */
    GlobalVar *gv = codegen_find_global(cg, base->value);
    if (!gv) {
        compile_error( "error: undeclared variable '%s'\n", base->value);
    }
    if ((gv->kind != TYPE_STRUCT && gv->kind != TYPE_UNION) || !gv->full_type) {
        compile_error( "error: '.' applied to non-struct/union '%s'\n", base->value);
    }
    StructField *f = find_struct_field(gv->full_type, field_name);
    if (!f) {
        compile_error( "error: '%s' has no member '%s'\n",
                type_kind_name(gv->kind), field_name);
    }
    emit_global_addr(cg, gv, f->offset);
    return f;
}

/*
 * Stage 31: emit the address of a struct field accessed via "->" and
 * leave it in rax.  The base may be an AST_VAR_REF naming a local
 * pointer-to-struct variable, or an AST_MEMBER_ACCESS (e.g. n.next->value).
 * Returns the StructField descriptor.
 */
static StructField *emit_arrow_addr(CodeGen *cg, ASTNode *node) {
    ASTNode *base = node->children[0];
    const char *field_name = node->value;

    /* Stage 37-02: chained dot-then-arrow (e.g. n.next->value). */
    if (base->type == AST_MEMBER_ACCESS) {
        StructField *inner = emit_member_addr(cg, base);
        if (inner->kind != TYPE_POINTER || !inner->full_type ||
            !inner->full_type->base || (inner->full_type->base->kind != TYPE_STRUCT &&
                                        inner->full_type->base->kind != TYPE_UNION)) {
            compile_error( "error: '->' applied to non-pointer-to-struct/union\n");
        }
        Type *st = inner->full_type->base;
        StructField *f = find_struct_field(st, field_name);
        if (!f) {
            compile_error( "error: '%s' has no member '%s'\n",
                    type_kind_name(st->kind), field_name);
        }
        fprintf(cg->output, "    mov rax, [rax]\n");
        if (f->offset != 0)
            fprintf(cg->output, "    add rax, %d\n", f->offset);
        return f;
    }

    /* Stage 41: support pointer-expression bases like (p+1)->field. */
    if (base->type != AST_VAR_REF) {
        codegen_expression(cg, base);
        Type *ptr_type = base->full_type;
        if (!ptr_type || ptr_type->kind != TYPE_POINTER ||
            !ptr_type->base || (ptr_type->base->kind != TYPE_STRUCT &&
                                ptr_type->base->kind != TYPE_UNION)) {
            compile_error( "error: '->' applied to non-pointer-to-struct/union\n");
        }
        StructField *f = find_struct_field(ptr_type->base, field_name);
        if (!f) {
            compile_error( "error: '%s' has no member '%s'\n",
                    type_kind_name(ptr_type->base->kind), field_name);
        }
        if (f->offset != 0)
            fprintf(cg->output, "    add rax, %d\n", f->offset);
        return f;
    }
    LocalVar *lv = codegen_find_var(cg, base->value);
    if (lv) {
        if (lv->kind != TYPE_POINTER || !lv->full_type ||
            !lv->full_type->base || (lv->full_type->base->kind != TYPE_STRUCT &&
                                      lv->full_type->base->kind != TYPE_UNION)) {
            compile_error(
                    "error: '->' applied to non-pointer-to-struct/union '%s'\n",
                    base->value);
        }
        Type *st = lv->full_type->base;
        StructField *f = find_struct_field(st, field_name);
        if (!f) {
            compile_error( "error: '%s' has no member '%s'\n",
                    type_kind_name(st->kind), field_name);
        }
        if (lv->is_static)
            fprintf(cg->output, "    mov rax, [rel %s]\n", lv->static_label);
        else
            fprintf(cg->output, "    mov rax, [rbp - %d]\n", lv->offset);
        if (f->offset != 0)
            fprintf(cg->output, "    add rax, %d\n", f->offset);
        return f;
    }
    /* Stage 119: fall back to global pointer-to-struct. */
    GlobalVar *gv = codegen_find_global(cg, base->value);
    if (!gv) {
        compile_error( "error: undeclared variable '%s'\n", base->value);
    }
    if (gv->kind != TYPE_POINTER || !gv->full_type ||
        !gv->full_type->base || (gv->full_type->base->kind != TYPE_STRUCT &&
                                  gv->full_type->base->kind != TYPE_UNION)) {
        compile_error(
                "error: '->' applied to non-pointer-to-struct/union '%s'\n",
                base->value);
    }
    {
        Type *st = gv->full_type->base;
        StructField *f = find_struct_field(st, field_name);
        if (!f) {
            compile_error( "error: '%s' has no member '%s'\n",
                    type_kind_name(st->kind), field_name);
        }
        emit_load_global(cg, sp(cg), gv->name, 8, 0);
        if (f->offset != 0)
            fprintf(cg->output, "    add rax, %d\n", f->offset);
        return f;
    }
}

/*
 * Stage 91-01: leave the address of a struct/union-valued expression in rax and
 * return its Type. Handles the forms that can appear as a by-value struct
 * argument, return value, or copy-assignment source: a struct variable, a
 * struct member/element, a dereferenced pointer-to-struct, and a struct-
 * returning function call (which codegen_expression materializes into scratch,
 * leaving the temp's address in rax).
 */
static Type *emit_struct_addr(CodeGen *cg, ASTNode *node) {
    switch (node->type) {
    case AST_VAR_REF: {
        LocalVar *lv = codegen_find_var(cg, node->value);
        if (lv) {
            if (!is_struct_or_union_kind(lv->kind) || !lv->full_type)
                compile_error( "error: '%s' is not a struct/union value\n", node->value);
            if (lv->is_static)
                fprintf(cg->output, "    lea rax, [rel %s]\n", lv->static_label);
            else
                fprintf(cg->output, "    lea rax, [rbp - %d]\n", lv->offset);
            return lv->full_type;
        }
        GlobalVar *gv = codegen_find_global(cg, node->value);
        if (!gv || !is_struct_or_union_kind(gv->kind) || !gv->full_type)
            compile_error( "error: '%s' is not a struct/union value\n", node->value);
        emit_global_addr(cg, gv, 0);
        return gv->full_type;
    }
    case AST_MEMBER_ACCESS: {
        StructField *f = emit_member_addr(cg, node);
        if (!is_struct_or_union_kind(f->kind) || !f->full_type)
            compile_error( "error: member '%s' is not a struct/union value\n", node->value);
        return f->full_type;
    }
    case AST_ARROW_ACCESS: {
        StructField *f = emit_arrow_addr(cg, node);
        if (!is_struct_or_union_kind(f->kind) || !f->full_type)
            compile_error( "error: member '%s' is not a struct/union value\n", node->value);
        return f->full_type;
    }
    case AST_ARRAY_INDEX: {
        Type *element = emit_array_index_addr(cg, node);
        if (!element || !is_struct_or_union_kind(element->kind))
            compile_error( "error: subscripted value is not a struct/union\n");
        return element;
    }
    case AST_DEREF: {
        codegen_expression(cg, node->children[0]);
        Type *pt = node->children[0]->full_type;
        if (!pt || pt->kind != TYPE_POINTER || !pt->base ||
            !is_struct_or_union_kind(pt->base->kind))
            compile_error( "error: dereferenced value is not a pointer to struct/union\n");
        return pt->base;
    }
    case AST_FUNCTION_CALL: {
        codegen_expression(cg, node);
        if (!node->full_type || !is_struct_or_union_kind(node->decl_type))
            compile_error( "error: call does not return a struct/union value\n");
        return node->full_type;
    }
    case AST_COMPOUND_LITERAL: {
        /* Stage 98: compound literal — codegen_expression initializes the
         * slot and leaves its address in rax.  After eval, full_type is
         * type_pointer(st), so return full_type->base (the struct type). */
        codegen_expression(cg, node);
        if (!node->full_type || !is_struct_or_union_kind(node->decl_type))
            compile_error( "error: compound literal is not a struct/union value\n");
        return node->full_type->base;
    }
    case AST_BUILTIN_VA_ARG: {
        /* Stage 130: va_arg(ap, struct T) leaves address of scratch slot in rax. */
        codegen_expression(cg, node);
        if (!node->full_type || !is_struct_or_union_kind(node->result_type))
            compile_error("error: va_arg does not yield a struct/union value\n");
        return node->full_type;
    }
    default:
        compile_error( "error: expression is not a usable struct/union value\n");
    }
    return NULL;
}

/*
 * Conservative upper bound on stack bytes needed for locals: 8 bytes
 * per scalar/pointer declaration, and the array's actual byte count
 * plus 7 bytes of alignment slack per array declaration. The
 * prologue rounds the total up to 16.
 */
static int compute_decl_bytes(ASTNode *node) {
    if (!node) return 0;
    int total = 0;
    if (node->type == AST_DECLARATION) {
        if (node->decl_type == TYPE_ARRAY && node->full_type) {
            total = node->full_type->size + 7;
        } else if ((node->decl_type == TYPE_STRUCT || node->decl_type == TYPE_UNION) &&
                   node->full_type) {
            /* Struct/union: actual size plus alignment slack for stack alignment. */
            total = node->full_type->size + (node->full_type->alignment - 1);
        } else {
            total = 8;
        }
    }
    for (int i = 0; i < node->child_count; i++) {
        total += compute_decl_bytes(node->children[i]);
    }
    return total;
}

/*
 * Stage 98: conservative upper bound on stack bytes needed for compound
 * literals in expression trees: actual size plus alignment slack.
 * Called before the prologue to contribute to the total frame size.
 */
static int compute_compound_literal_bytes(ASTNode *node) {
    if (!node) return 0;
    int total = 0;
    if (node->type == AST_COMPOUND_LITERAL) {
        int sz, align;
        if (node->full_type) {
            sz = node->full_type->size;
            align = node->full_type->alignment;
        } else {
            sz = type_kind_bytes(node->decl_type);
            align = sz;
        }
        total = sz + (align > 1 ? align - 1 : 0);
    }
    for (int i = 0; i < node->child_count; i++)
        total += compute_compound_literal_bytes(node->children[i]);
    return total;
}

/*
 * Stage 91-01: bytes of frame scratch needed to materialize the results of
 * struct-returning function calls in a body. Each such call gets its own slot
 * (the simple bump allocator below never frees), sized to the rounded struct
 * size plus alignment slack. Register-class returns need a slot to spill
 * rax:rdx into; memory-class returns use the slot directly as the sret buffer.
 */
static int compute_struct_ret_bytes(CodeGen *cg, ASTNode *node) {
    if (!node) return 0;
    int total = 0;
    if (node->type == AST_FUNCTION_CALL) {
        ASTNode *callee = codegen_find_function_decl(cg, node->value);
        if (callee && is_struct_or_union_kind(callee->decl_type) && callee->full_type) {
            int sz = callee->full_type->size;
            total += ((sz + 7) & ~7) + 8;
        }
    }
    /* Stage 130: va_arg(ap, struct T) also needs a scratch slot. */
    if (node->type == AST_BUILTIN_VA_ARG) {
        TypeKind vk = node->full_type ? node->full_type->kind
                                      : (TypeKind)node->decl_type;
        if (is_struct_or_union_kind(vk) && node->full_type
                && node->full_type->size > 0) {
            int sz = node->full_type->size;
            total += ((sz + 7) & ~7) + 8;
        }
    }
    for (int i = 0; i < node->child_count; i++)
        total += compute_struct_ret_bytes(cg, node->children[i]);
    return total;
}

/*
 * Stage 98: walk an expression (or statement) subtree and reserve stack
 * space for each AST_COMPOUND_LITERAL node encountered, storing the
 * rbp-relative offset in node->byte_length.  Called once per function
 * after the prologue and parameter-binding are complete.
 */
static void scan_expr_compound_literals(CodeGen *cg, ASTNode *node) {
    if (!node) return;
    if (node->type == AST_COMPOUND_LITERAL) {
        int sz, align;
        if (node->full_type) {
            sz = node->full_type->size;
            align = node->full_type->alignment;
        } else {
            sz = type_kind_bytes(node->decl_type);
            align = sz;
        }
        cg->stack_offset += sz;
        if (align > 1)
            cg->stack_offset = (cg->stack_offset + align - 1) & ~(align - 1);
        node->byte_length = cg->stack_offset;
        /* Recurse into children (the initializer list) to handle nested
         * compound literals. */
        for (int i = 0; i < node->child_count; i++)
            scan_expr_compound_literals(cg, node->children[i]);
        return;
    }
    for (int i = 0; i < node->child_count; i++)
        scan_expr_compound_literals(cg, node->children[i]);
}

/*
 * Claim a struct-return scratch slot of `size` bytes and return its rbp
 * offset (the slot occupies [rbp-offset .. rbp-offset+size-1], matching the
 * struct local layout convention). The region was reserved in the prologue.
 */
static int claim_struct_ret_temp(CodeGen *cg, int size) {
    int rs = (size + 7) & ~7;
    cg->struct_ret_scratch_cursor += rs;
    return cg->struct_ret_scratch_cursor;
}

/*
 * Integer promotion: char/short are promoted to int for use in
 * arithmetic. int and long stay as-is. Stage 11-03: signed only.
 */
static TypeKind promote_kind(TypeKind t) {
    return (t == TYPE_LONG || t == TYPE_LONG_LONG || t == TYPE_UNSIGNED_LONG_LONG)
           ? TYPE_LONG : TYPE_INT;
}

/*
 * Common integer type for a binary arithmetic operator (after
 * promotion). Any long operand makes the result long; otherwise int.
 */
static TypeKind common_arith_kind(TypeKind a, TypeKind b) {
    if (promote_kind(a) == TYPE_LONG || promote_kind(b) == TYPE_LONG) {
        return TYPE_LONG;
    }
    return TYPE_INT;
}

/* Stage 110: Usual Arithmetic Conversions for real types (C99 §6.3.1.8).
 * Returns TYPE_DOUBLE if either operand is double, TYPE_FLOAT if either
 * is float, otherwise falls through to common_arith_kind for integers. */
static TypeKind fp_common_arith_kind(TypeKind a, TypeKind b) {
    if (a == TYPE_DOUBLE || b == TYPE_DOUBLE) return TYPE_DOUBLE;
    if (a == TYPE_FLOAT  || b == TYPE_FLOAT)  return TYPE_FLOAT;
    return common_arith_kind(a, b);
}

/*
 * Stage 40: Usual arithmetic conversion signedness rule.
 * Returns 1 if the result of operating on two values with the given
 * promoted kinds and signedness should be treated as unsigned.
 * Implements the C99 UAC rules for the integer ranks we support
 * (int rank 3, long rank 4):
 *   same signedness    → use that signedness (higher rank wins kind)
 *   uint + slong       → signed (long can hold all uint values)
 *   ulong + sint       → unsigned (unsigned rank >= signed rank)
 *   uint + sint        → unsigned (same rank; unsigned wins)
 *   ulong + slong      → unsigned (same rank; unsigned wins)
 */
static int uac_is_unsigned(TypeKind ak, int au, TypeKind bk, int bu) {
    if (ak == TYPE_CHAR || ak == TYPE_SHORT) ak = TYPE_INT;
    if (bk == TYPE_CHAR || bk == TYPE_SHORT) bk = TYPE_INT;
    /* Normalize long long to long for rank comparisons — same 8-byte rank. */
    if (ak == TYPE_LONG_LONG || ak == TYPE_UNSIGNED_LONG_LONG) ak = TYPE_LONG;
    if (bk == TYPE_LONG_LONG || bk == TYPE_UNSIGNED_LONG_LONG) bk = TYPE_LONG;
    if (au == bu) return au;
    /* Different signedness. */
    int ulong_present = (au && ak == TYPE_LONG) || (bu && bk == TYPE_LONG);
    int slong_present = (!au && ak == TYPE_LONG) || (!bu && bk == TYPE_LONG);
    if (ulong_present) return 1;   /* unsigned long beats everything */
    if (slong_present) return 0;   /* signed long beats unsigned int */
    return 1;                       /* unsigned int beats signed int */
}

/*
 * Map a local's storage size to its post-promotion type. A size-8
 * local is long; any smaller size promotes to int when used in an
 * expression (sign-extended on load).
 */
static TypeKind type_kind_from_size(int size) {
    return (size == 8) ? TYPE_LONG : TYPE_INT;
}

/*
 * Resolve the C type of an expression for sizeof purposes — without
 * emitting any code and without applying the integer promotions that
 * `expr_result_type` applies to variable references.  The distinction
 * matters: sizeof(char_var) == 1, but sizeof(char_var + 1) == 4
 * because the addition promotes char to int.
 *
 * Rules:
 *   VAR_REF         → declared kind (TYPE_CHAR, TYPE_SHORT, TYPE_INT,
 *                      TYPE_LONG, TYPE_POINTER)
 *   DEREF(*p)       → kind of the pointee type
 *   ARRAY_INDEX     → kind of the element type
 *   binary arith    → apply promote_kind to each operand, then
 *                     common_arith_kind (matches the usual arithmetic
 *                     conversion rule used in expression evaluation)
 *   INT_LITERAL     → node->decl_type (TYPE_INT or TYPE_LONG)
 *   CHAR_LITERAL    → TYPE_INT (C char literals have type int)
 *   prefix/postfix  → kind of the operand variable
 *   assignment      → kind of the LHS
 *   cast            → node->decl_type
 *   function call   → declared return type (node->decl_type)
 */
static TypeKind sizeof_type_of_expr(CodeGen *cg, ASTNode *node) {
    if (!node) return TYPE_INT;
    switch (node->type) {
    case AST_INT_LITERAL:
        return node->decl_type;
    case AST_CHAR_LITERAL:
        return TYPE_INT;
    case AST_VAR_REF: {
        LocalVar *lv = codegen_find_var(cg, node->value);
        if (lv) return lv->kind;
        GlobalVar *gv = codegen_find_global(cg, node->value);
        if (gv) return gv->kind;
        return TYPE_INT;
    }
    case AST_DEREF: {
        ASTNode *operand = node->children[0];
        if (operand->type == AST_VAR_REF) {
            LocalVar *lv = codegen_find_var(cg, operand->value);
            if (lv && lv->full_type && lv->kind == TYPE_POINTER &&
                lv->full_type->base) {
                return lv->full_type->base->kind;
            }
            GlobalVar *gv = codegen_find_global(cg, operand->value);
            if (gv && gv->full_type && gv->kind == TYPE_POINTER &&
                gv->full_type->base) {
                return gv->full_type->base->kind;
            }
        }
        return TYPE_INT;
    }
    case AST_ARRAY_INDEX: {
        ASTNode *base = node->children[0];
        if (base->type == AST_VAR_REF) {
            LocalVar *lv = codegen_find_var(cg, base->value);
            if (lv && lv->full_type &&
                (lv->kind == TYPE_ARRAY || lv->kind == TYPE_POINTER) &&
                lv->full_type->base) {
                return lv->full_type->base->kind;
            }
            GlobalVar *gv = codegen_find_global(cg, base->value);
            if (gv && gv->full_type &&
                (gv->kind == TYPE_ARRAY || gv->kind == TYPE_POINTER) &&
                gv->full_type->base) {
                return gv->full_type->base->kind;
            }
        }
        return TYPE_INT;
    }
    case AST_BINARY_OP: {
        const char *op = node->value;
        if (strcmp(op, "+") == 0 || strcmp(op, "-") == 0 ||
            strcmp(op, "*") == 0 || strcmp(op, "/") == 0 ||
            strcmp(op, "%") == 0 || strcmp(op, "&") == 0 ||
            strcmp(op, "^") == 0 || strcmp(op, "|") == 0) {
            TypeKind lt = sizeof_type_of_expr(cg, node->children[0]);
            TypeKind rt = sizeof_type_of_expr(cg, node->children[1]);
            /* Stage 110: FP UAC before integer promotion rules. */
            if (type_is_fp(lt) || type_is_fp(rt))
                return fp_common_arith_kind(lt, rt);
            /* Stage 136: pointer arithmetic → pointer/ptrdiff_t (both size 8). */
            if (lt == TYPE_POINTER || lt == TYPE_ARRAY ||
                rt == TYPE_POINTER || rt == TYPE_ARRAY)
                return TYPE_POINTER;
            return common_arith_kind(promote_kind(lt), promote_kind(rt));
        }
        if (strcmp(op, "<<") == 0 || strcmp(op, ">>") == 0) {
            return promote_kind(sizeof_type_of_expr(cg, node->children[0]));
        }
        return TYPE_INT; /* comparisons, &&, || */
    }
    case AST_UNARY_OP: {
        const char *op = node->value;
        if (strcmp(op, "+") == 0 || strcmp(op, "-") == 0 ||
            strcmp(op, "~") == 0) {
            TypeKind ct = sizeof_type_of_expr(cg, node->children[0]);
            /* Stage 110: FP unary preserves the FP type. */
            if (type_is_fp(ct)) return ct;
            return promote_kind(ct);
        }
        return TYPE_INT; /* ! */
    }
    case AST_STRING_LITERAL:
        return TYPE_POINTER;
    case AST_ADDR_OF:
        return TYPE_POINTER;
    case AST_CAST:
        return node->decl_type;
    case AST_FUNCTION_CALL:
        return node->decl_type;
    case AST_INDIRECT_CALL:
        return node->decl_type ? node->decl_type : TYPE_INT;
    case AST_PREFIX_INC_DEC:
    case AST_POSTFIX_INC_DEC:
        return sizeof_type_of_expr(cg, node->children[0]);
    case AST_ASSIGNMENT: {
        if (node->value && node->value[0] != '\0') {
            LocalVar *lv = codegen_find_var(cg, node->value);
            if (lv) return lv->kind;
            GlobalVar *gv = codegen_find_global(cg, node->value);
            if (gv) return gv->kind;
        } else if (node->child_count > 0) {
            return sizeof_type_of_expr(cg, node->children[0]);
        }
        return TYPE_INT;
    }
    case AST_COMMA_EXPR:
        return sizeof_type_of_expr(cg, node->children[1]);
    case AST_MEMBER_ACCESS: {
        ASTNode *base = node->children[0];
        if (base->type == AST_VAR_REF) {
            Type *struct_type = NULL;
            LocalVar *lv = codegen_find_var(cg, base->value);
            if (lv && (lv->kind == TYPE_STRUCT || lv->kind == TYPE_UNION))
                struct_type = lv->full_type;
            /* Stage 119: fall back to global struct when local not found. */
            if (!struct_type) {
                GlobalVar *gv = codegen_find_global(cg, base->value);
                if (gv && (gv->kind == TYPE_STRUCT || gv->kind == TYPE_UNION))
                    struct_type = gv->full_type;
            }
            if (struct_type) {
                StructField *f = find_struct_field(struct_type, node->value);
                if (f) {
                    if (type_is_fp(f->kind)) return f->kind;
                    return f->kind;
                }
            }
        }
        /* Stage 34: (*ptr).field */
        if (base->type == AST_DEREF && base->child_count > 0 &&
            base->children[0]->type == AST_VAR_REF) {
            LocalVar *plv = codegen_find_var(cg, base->children[0]->value);
            if (plv && plv->kind == TYPE_POINTER && plv->full_type &&
                plv->full_type->base &&
                (plv->full_type->base->kind == TYPE_STRUCT ||
                 plv->full_type->base->kind == TYPE_UNION)) {
                StructField *f = find_struct_field(plv->full_type->base, node->value);
                if (f) {
                    if (type_is_fp(f->kind)) return f->kind;
                    return f->kind;
                }
            }
        }
        /* Stage 117: arr[i].field — base is a subscript expression. */
        if (base->type == AST_ARRAY_INDEX && base->child_count > 0) {
            ASTNode *arr_base = base->children[0];
            Type *elem_type = NULL;
            if (arr_base->type == AST_VAR_REF) {
                LocalVar *lv = codegen_find_var(cg, arr_base->value);
                if (lv && lv->full_type &&
                    (lv->kind == TYPE_ARRAY || lv->kind == TYPE_POINTER))
                    elem_type = lv->full_type->base;
                if (!elem_type) {
                    GlobalVar *gv = codegen_find_global(cg, arr_base->value);
                    if (gv && gv->full_type &&
                        (gv->kind == TYPE_ARRAY || gv->kind == TYPE_POINTER))
                        elem_type = gv->full_type->base;
                }
            }
            if (elem_type &&
                (elem_type->kind == TYPE_STRUCT || elem_type->kind == TYPE_UNION)) {
                StructField *f = find_struct_field(elem_type, node->value);
                if (f) {
                    if (type_is_fp(f->kind)) return f->kind;
                    return (f->kind == TYPE_POINTER) ? TYPE_POINTER
                           : promote_kind(f->kind);
                }
            }
        }
        return TYPE_INT;
    }
    case AST_ARROW_ACCESS: {
        ASTNode *base = node->children[0];
        if (base->type == AST_VAR_REF) {
            Type *ptr_base = NULL;
            LocalVar *lv = codegen_find_var(cg, base->value);
            if (lv && lv->kind == TYPE_POINTER && lv->full_type &&
                lv->full_type->base &&
                (lv->full_type->base->kind == TYPE_STRUCT ||
                 lv->full_type->base->kind == TYPE_UNION))
                ptr_base = lv->full_type->base;
            /* Stage 119: fall back to global pointer-to-struct. */
            if (!ptr_base) {
                GlobalVar *gv = codegen_find_global(cg, base->value);
                if (gv && gv->kind == TYPE_POINTER && gv->full_type &&
                    gv->full_type->base &&
                    (gv->full_type->base->kind == TYPE_STRUCT ||
                     gv->full_type->base->kind == TYPE_UNION))
                    ptr_base = gv->full_type->base;
            }
            if (ptr_base) {
                StructField *f = find_struct_field(ptr_base, node->value);
                if (f) {
                    if (type_is_fp(f->kind)) return f->kind;
                    return f->kind;
                }
            }
        }
        return TYPE_INT;
    }
    default:
        return TYPE_INT;
    }
}

/*
 * Compute the result type of an expression and record it on the node.
 * Stage 11-03 tracks this for the operators brought into scope:
 * literals, identifiers, unary +/-, binary +/-/·//, and assignment.
 * Stage 11-05-02 adds function-call expressions, whose type is the
 * callee's declared return type (recorded on `decl_type` by the
 * parser). Operators that remain 32-bit in this stage (comparisons,
 * logical, inc/dec) report TYPE_INT so callers keep the 32-bit path.
 */
static TypeKind expr_result_type(CodeGen *cg, ASTNode *node) {
    if (!node) return TYPE_INT;
    TypeKind t = TYPE_INT;
    switch (node->type) {
    case AST_INT_LITERAL:
        t = node->decl_type;
        break;
    case AST_CHAR_LITERAL:
        t = TYPE_INT;
        break;
    case AST_FLOAT_LITERAL:
        /* Stage 110: float/double literal — decl_type carries TYPE_FLOAT or TYPE_DOUBLE. */
        t = node->decl_type;
        break;
    case AST_VAR_REF: {
        LocalVar *lv = codegen_find_var(cg, node->value);
        if (lv) {
            if (lv->kind == TYPE_POINTER || lv->kind == TYPE_ARRAY) {
                /* Stage 13-03: an array name in a value context decays to
                 * a pointer to its element type. */
                t = TYPE_POINTER;
            } else if (type_is_fp(lv->kind)) {
                /* Stage 110: float/double local — return the declared kind directly. */
                t = lv->kind;
            } else if (is_struct_or_union_kind(lv->kind)) {
                /* Stage 130: preserve struct/union kind so compute_call_layout
                 * can classify variadic struct arguments correctly. */
                t = lv->kind;
            } else {
                t = promote_kind(type_kind_from_size(lv->size));
            }
        } else {
            GlobalVar *gv = codegen_find_global(cg, node->value);
            if (gv && (gv->kind == TYPE_POINTER || gv->kind == TYPE_ARRAY)) {
                t = TYPE_POINTER;
            } else if (gv && type_is_fp(gv->kind)) {
                /* Stage 110: float/double global — return the declared kind directly. */
                t = gv->kind;
            } else if (gv && is_struct_or_union_kind(gv->kind)) {
                t = gv->kind;
            } else {
                t = gv ? promote_kind(type_kind_from_size(gv->size)) : TYPE_INT;
            }
        }
        break;
    }
    case AST_ADDR_OF:
        t = TYPE_POINTER;
        break;
    case AST_UNARY_OP:
        if (strcmp(node->value, "+") == 0 ||
            strcmp(node->value, "-") == 0 ||
            strcmp(node->value, "~") == 0) {
            TypeKind ct = expr_result_type(cg, node->children[0]);
            /* Stage 110: FP unary preserves the FP type. */
            if (type_is_fp(ct)) { t = ct; break; }
            t = promote_kind(ct);
        } else {
            t = TYPE_INT; /* ! stays 32-bit */
        }
        break;
    case AST_BINARY_OP: {
        const char *op = node->value;
        if (strcmp(op, "+") == 0 || strcmp(op, "-") == 0 ||
            strcmp(op, "*") == 0 || strcmp(op, "/") == 0 ||
            strcmp(op, "%") == 0) {
            TypeKind lt = expr_result_type(cg, node->children[0]);
            TypeKind rt = expr_result_type(cg, node->children[1]);
            /* Stage 110: FP UAC before pointer/integer rules. */
            if (type_is_fp(lt) || type_is_fp(rt)) {
                t = fp_common_arith_kind(lt, rt);
                break;
            }
            /* Stage 13-04: pointer arithmetic — `T* +/- int` and
             * `int + T*` produce a pointer. Validation of the
             * specific combinations happens in codegen. */
            if ((strcmp(op, "+") == 0 || strcmp(op, "-") == 0) &&
                (lt == TYPE_POINTER || rt == TYPE_POINTER)) {
                t = TYPE_POINTER;
            } else {
                t = common_arith_kind(lt, rt);
            }
        } else if (strcmp(op, "<<") == 0 || strcmp(op, ">>") == 0) {
            /* Stage 16-03: shift result type follows the promoted
             * type of the LEFT operand only. The right operand is a
             * shift count and does not participate. */
            t = promote_kind(expr_result_type(cg, node->children[0]));
        } else if (strcmp(op, "&") == 0 || strcmp(op, "^") == 0 ||
                   strcmp(op, "|") == 0) {
            /* Stage 16-04: bitwise binary operators use the standard
             * common-arithmetic-type rule (char/short/int → int;
             * either side long → long). Pointer operands are
             * rejected at codegen. */
            TypeKind lt = expr_result_type(cg, node->children[0]);
            TypeKind rt = expr_result_type(cg, node->children[1]);
            t = common_arith_kind(lt, rt);
        } else {
            t = TYPE_INT; /* comparisons, && , || stay 32-bit */
        }
        break;
    }
    case AST_ASSIGNMENT: {
        LocalVar *lv = codegen_find_var(cg, node->value);
        t = lv ? type_kind_from_size(lv->size) : TYPE_INT;
        break;
    }
    case AST_FUNCTION_CALL:
        t = node->decl_type;
        break;
    case AST_INDIRECT_CALL:
        t = node->decl_type ? node->decl_type : TYPE_INT;
        break;
    case AST_CAST:
        t = node->decl_type;
        break;
    case AST_ARRAY_INDEX: {
        /* The result is the element type, promoted to int for
         * char/short. Pointer elements stay TYPE_POINTER. The base
         * may be an array local (Stage 13-02) or a pointer local
         * (Stage 13-03).
         * Stage 114: FP element types (float/double) return their kind
         * directly so the FP binary operator path is correctly entered. */
        ASTNode *base_node = node->children[0];
        if (base_node->type == AST_VAR_REF) {
            LocalVar *lv = codegen_find_var(cg, base_node->value);
            if (lv && lv->full_type &&
                (lv->kind == TYPE_ARRAY || lv->kind == TYPE_POINTER)) {
                Type *element = lv->full_type->base;
                if (element->kind == TYPE_POINTER) {
                    t = TYPE_POINTER;
                } else if (type_is_fp(element->kind)) {
                    t = element->kind;
                } else {
                    t = promote_kind(type_kind_from_size(element->size));
                }
            } else if (!lv) {
                GlobalVar *gv = codegen_find_global(cg, base_node->value);
                if (gv && gv->full_type &&
                    (gv->kind == TYPE_ARRAY || gv->kind == TYPE_POINTER)) {
                    Type *element = gv->full_type->base;
                    if (element->kind == TYPE_POINTER) {
                        t = TYPE_POINTER;
                    } else if (type_is_fp(element->kind)) {
                        t = element->kind;
                    } else {
                        t = promote_kind(type_kind_from_size(element->size));
                    }
                }
            }
        }
        break;
    }
    case AST_SIZEOF_TYPE:
    case AST_SIZEOF_EXPR:
        t = TYPE_LONG;
        break;
    case AST_COMMA_EXPR:
        t = expr_result_type(cg, node->children[1]);
        break;
    case AST_MEMBER_ACCESS: {
        ASTNode *base_node = node->children[0];
        if (base_node->type == AST_VAR_REF) {
            Type *struct_type = NULL;
            LocalVar *lv = codegen_find_var(cg, base_node->value);
            if (lv && (lv->kind == TYPE_STRUCT || lv->kind == TYPE_UNION))
                struct_type = lv->full_type;
            /* Stage 119: fall back to global struct when local not found. */
            if (!struct_type) {
                GlobalVar *gv = codegen_find_global(cg, base_node->value);
                if (gv && (gv->kind == TYPE_STRUCT || gv->kind == TYPE_UNION))
                    struct_type = gv->full_type;
            }
            if (struct_type) {
                StructField *f = find_struct_field(struct_type, node->value);
                if (f) {
                    /* Stage 85: array member decays to pointer-to-element. */
                    if (f->kind == TYPE_ARRAY && f->full_type && f->full_type->base) {
                        t = TYPE_POINTER;
                        node->full_type = type_pointer(f->full_type->base);
                    } else if (type_is_fp(f->kind)) {
                        /* Stage 117: FP fields return their kind directly. */
                        t = f->kind;
                    } else {
                        t = (f->kind == TYPE_POINTER) ? TYPE_POINTER
                            : promote_kind(f->kind);
                        if (f->kind == TYPE_POINTER) node->full_type = f->full_type;
                    }
                }
            }
        }
        /* Stage 34: (*ptr).field */
        if (base_node->type == AST_DEREF && base_node->child_count > 0 &&
            base_node->children[0]->type == AST_VAR_REF) {
            Type *ptr_base = NULL;
            LocalVar *plv = codegen_find_var(cg, base_node->children[0]->value);
            if (plv && plv->kind == TYPE_POINTER && plv->full_type &&
                plv->full_type->base &&
                (plv->full_type->base->kind == TYPE_STRUCT ||
                 plv->full_type->base->kind == TYPE_UNION))
                ptr_base = plv->full_type->base;
            /* Stage 119: fall back to global pointer-to-struct. */
            if (!ptr_base) {
                GlobalVar *gv = codegen_find_global(cg, base_node->children[0]->value);
                if (gv && gv->kind == TYPE_POINTER && gv->full_type &&
                    gv->full_type->base &&
                    (gv->full_type->base->kind == TYPE_STRUCT ||
                     gv->full_type->base->kind == TYPE_UNION))
                    ptr_base = gv->full_type->base;
            }
            if (ptr_base) {
                StructField *f = find_struct_field(ptr_base, node->value);
                if (f) {
                    /* Stage 85: array member decays to pointer-to-element. */
                    if (f->kind == TYPE_ARRAY && f->full_type && f->full_type->base) {
                        t = TYPE_POINTER;
                        node->full_type = type_pointer(f->full_type->base);
                    } else if (type_is_fp(f->kind)) {
                        /* Stage 117: FP fields return their kind directly. */
                        t = f->kind;
                    } else {
                        t = (f->kind == TYPE_POINTER) ? TYPE_POINTER
                            : promote_kind(f->kind);
                        if (f->kind == TYPE_POINTER) node->full_type = f->full_type;
                    }
                }
            }
        }
        /* Stage 117: arr[i].field — base is a subscript expression. */
        if (base_node->type == AST_ARRAY_INDEX && base_node->child_count > 0) {
            ASTNode *arr_base = base_node->children[0];
            Type *elem_type = NULL;
            if (arr_base->type == AST_VAR_REF) {
                LocalVar *lv = codegen_find_var(cg, arr_base->value);
                if (lv && lv->full_type &&
                    (lv->kind == TYPE_ARRAY || lv->kind == TYPE_POINTER))
                    elem_type = lv->full_type->base;
                if (!elem_type) {
                    GlobalVar *gv = codegen_find_global(cg, arr_base->value);
                    if (gv && gv->full_type &&
                        (gv->kind == TYPE_ARRAY || gv->kind == TYPE_POINTER))
                        elem_type = gv->full_type->base;
                }
            }
            if (elem_type &&
                (elem_type->kind == TYPE_STRUCT || elem_type->kind == TYPE_UNION)) {
                StructField *f = find_struct_field(elem_type, node->value);
                if (f) {
                    if (f->kind == TYPE_ARRAY && f->full_type && f->full_type->base) {
                        t = TYPE_POINTER;
                        node->full_type = type_pointer(f->full_type->base);
                    } else if (type_is_fp(f->kind)) {
                        t = f->kind;
                    } else {
                        t = (f->kind == TYPE_POINTER) ? TYPE_POINTER
                            : promote_kind(f->kind);
                        if (f->kind == TYPE_POINTER) node->full_type = f->full_type;
                    }
                }
            }
        }
        break;
    }
    case AST_ARROW_ACCESS: {
        ASTNode *base_node = node->children[0];
        if (base_node->type == AST_VAR_REF) {
            Type *ptr_base = NULL;
            LocalVar *lv = codegen_find_var(cg, base_node->value);
            if (lv && lv->kind == TYPE_POINTER && lv->full_type &&
                lv->full_type->base &&
                (lv->full_type->base->kind == TYPE_STRUCT ||
                 lv->full_type->base->kind == TYPE_UNION))
                ptr_base = lv->full_type->base;
            /* Stage 119: fall back to global pointer-to-struct. */
            if (!ptr_base) {
                GlobalVar *gv = codegen_find_global(cg, base_node->value);
                if (gv && gv->kind == TYPE_POINTER && gv->full_type &&
                    gv->full_type->base &&
                    (gv->full_type->base->kind == TYPE_STRUCT ||
                     gv->full_type->base->kind == TYPE_UNION))
                    ptr_base = gv->full_type->base;
            }
            if (ptr_base) {
                StructField *f = find_struct_field(ptr_base, node->value);
                if (f) {
                    /* Stage 85: array member decays to pointer-to-element. */
                    if (f->kind == TYPE_ARRAY && f->full_type && f->full_type->base) {
                        t = TYPE_POINTER;
                        node->full_type = type_pointer(f->full_type->base);
                    } else if (type_is_fp(f->kind)) {
                        /* Stage 117: FP fields return their kind directly. */
                        t = f->kind;
                    } else {
                        t = (f->kind == TYPE_POINTER) ? TYPE_POINTER
                            : promote_kind(f->kind);
                        if (f->kind == TYPE_POINTER) node->full_type = f->full_type;
                    }
                }
            }
        }
        break;
    }
    default:
        t = TYPE_INT;
        break;
    }
    node->result_type = t;
    return t;
}

/*
 * Stage 80: prefix/postfix ++ and -- on a general modifiable lvalue that is
 * not a bare identifier — *p, a[i], s.field, p->field, and chains thereof.
 * The element address is computed once via the same per-kind address helpers
 * the assignment path uses (which preserve their base on the stack across
 * index/sub-expression evaluation), the value is loaded with the element
 * width, adjusted (pointers scale by the pointee size; integers step by one)
 * and stored back. The expression result is the new value for prefix forms
 * and the old value for postfix forms. Non-lvalue operands are rejected here.
 */
static void codegen_inc_dec_general(CodeGen *cg, ASTNode *node) {
    ASTNode *operand = node->children[0];
    int is_inc  = strcmp(node->value, "++") == 0;
    int is_post = node->type == AST_POSTFIX_INC_DEC;
    TypeKind kind;
    Type *full = NULL;
    int sz = 0;

    /* Compute &operand into rax and recover the element type. */
    if (operand->type == AST_ARRAY_INDEX) {
        Type *element = emit_array_index_addr(cg, operand);
        kind = element->kind;
        full = element;
        sz = type_size(element);
    } else if (operand->type == AST_MEMBER_ACCESS) {
        StructField *f = emit_member_addr(cg, operand);
        kind = f->kind;
        full = f->full_type;
        sz = full ? type_size(full) : 0;
    } else if (operand->type == AST_ARROW_ACCESS) {
        StructField *f = emit_arrow_addr(cg, operand);
        kind = f->kind;
        full = f->full_type;
        sz = full ? type_size(full) : 0;
    } else if (operand->type == AST_DEREF) {
        codegen_expression(cg, operand->children[0]);   /* pointer -> rax */
        Type *pt = operand->children[0]->full_type;
        if (!pt || pt->kind != TYPE_POINTER) {
            compile_error( "error: cannot dereference non-pointer value\n");
        }
        Type *base = pt->base;
        if (base && base->is_const) {
            compile_error(
                    "error: assignment through pointer to const-qualified type\n");
        }
        kind = base ? base->kind : TYPE_INT;
        full = base;
        sz = base ? type_size(base) : 4;
    } else {
        compile_error( "error: operand of ++/-- must be a modifiable lvalue\n");
        return;
    }

    if (sz == 0) {
        switch (kind) {
        case TYPE_CHAR:  sz = 1; break;
        case TYPE_SHORT: sz = 2; break;
        case TYPE_LONG_LONG:
        case TYPE_UNSIGNED_LONG_LONG:
        case TYPE_LONG:
        case TYPE_POINTER: sz = 8; break;
        default: sz = 4; break;
        }
    }

    /* Pointer increments scale by the pointee size. */
    int step = 1;
    if (kind == TYPE_POINTER && full && full->base) {
        step = type_size(full->base);
    }

    /* rbx = &operand (preserved across the load/adjust/store). */
    fprintf(cg->output, "    mov rbx, rax\n");

    /* Stage 120: FP struct member ++/-- — use SSE2 instructions. */
    if (kind == TYPE_DOUBLE || kind == TYPE_FLOAT) {
        int use_double = (kind == TYPE_DOUBLE);
        if (use_double) {
            cg->fp_one_f64_emitted = 1;
            if (is_post) {
                fprintf(cg->output, "    movsd xmm1, [rbx]\n");
            }
            fprintf(cg->output, "    movsd xmm0, [rbx]\n");
            if (is_inc)
                fprintf(cg->output, "    addsd xmm0, [rel Lfp_one_f64]\n");
            else
                fprintf(cg->output, "    subsd xmm0, [rel Lfp_one_f64]\n");
            fprintf(cg->output, "    movsd [rbx], xmm0\n");
            if (is_post)
                fprintf(cg->output, "    movsd xmm0, xmm1\n");
        } else {
            cg->fp_one_f32_emitted = 1;
            if (is_post) {
                fprintf(cg->output, "    movss xmm1, [rbx]\n");
            }
            fprintf(cg->output, "    movss xmm0, [rbx]\n");
            if (is_inc)
                fprintf(cg->output, "    addss xmm0, [rel Lfp_one_f32]\n");
            else
                fprintf(cg->output, "    subss xmm0, [rel Lfp_one_f32]\n");
            fprintf(cg->output, "    movss [rbx], xmm0\n");
            if (is_post)
                fprintf(cg->output, "    movss xmm0, xmm1\n");
        }
        node->result_type = kind;
        return;
    }

    /* Load the current value into rax with the element width. Mirrors the
     * sign-extending rvalue load paths used for these lvalue kinds. */
    switch (sz) {
    case 1: fprintf(cg->output, "    movsx eax, byte [rbx]\n"); break;
    case 2: fprintf(cg->output, "    movsx eax, word [rbx]\n"); break;
    case 8: fprintf(cg->output, "    mov rax, [rbx]\n"); break;
    case 4:
    default: fprintf(cg->output, "    mov eax, [rbx]\n"); break;
    }

    /* Postfix: keep the old value to return after the store. */
    if (is_post) {
        fprintf(cg->output, "    mov rcx, rax\n");  /* save old value */
    }

    /* Adjust. Pointers and 8-byte integers use 64-bit ops. */
    if (sz == 8) {
        if (is_inc) fprintf(cg->output, "    add rax, %d\n", step);
        else        fprintf(cg->output, "    sub rax, %d\n", step);
    } else {
        if (is_inc) fprintf(cg->output, "    add eax, %d\n", step);
        else        fprintf(cg->output, "    sub eax, %d\n", step);
    }

    /* Store the new value back through the saved address. */
    switch (sz) {
    case 1: fprintf(cg->output, "    mov [rbx], al\n"); break;
    case 2: fprintf(cg->output, "    mov [rbx], ax\n"); break;
    case 8: fprintf(cg->output, "    mov [rbx], rax\n"); break;
    case 4:
    default: fprintf(cg->output, "    mov [rbx], eax\n"); break;
    }

    /* Result: old value (postfix) or new value (prefix), in rax. */
    if (is_post) {
        fprintf(cg->output, "    mov rax, rcx\n");  /* result: old value */
    }

    node->result_type = (kind == TYPE_POINTER) ? TYPE_POINTER
                        : promote_kind(kind);
    if (kind == TYPE_POINTER && full) {
        node->full_type = full;
    }
}

static void codegen_expression(CodeGen *cg, ASTNode *node) {
    cg_mark(node);
    if (node->type == AST_INT_LITERAL) {
        if (node->decl_type == TYPE_LONG ||
            node->decl_type == TYPE_LONG_LONG ||
            node->decl_type == TYPE_UNSIGNED_LONG_LONG) {
            fprintf(cg->output, "    mov rax, %s\n", node->value);
            node->result_type = TYPE_LONG;
        } else {
            fprintf(cg->output, "    mov eax, %s\n", node->value);
            node->result_type = TYPE_INT;
        }
        /* node->is_unsigned was set by the parser from the U/u suffix. */
        return;
    }
    if (node->type == AST_CHAR_LITERAL) {
        /* Stage 15-02: a character constant has type int. The decoded
         * byte sits at node->value[0]; emit the integer value
         * directly so downstream consumers (return, arithmetic, etc.)
         * see a 32-bit int in eax. */
        unsigned char b = (unsigned char)node->value[0];
        fprintf(cg->output, "    mov eax, %d\n", b);
        node->result_type = TYPE_INT;
        return;
    }
    if (node->type == AST_FLOAT_LITERAL) {
        /* Stage 109: float/double literal — load from .rodata via Lfc<N>.
         * Each unique raw text gets a label; NASM converts the decimal
         * value to IEEE 754 via DD (float) or DQ (double). */
        int idx = codegen_intern_fp_literal(cg, node->value, node->decl_type);
        if (node->decl_type == TYPE_FLOAT)
            fprintf(cg->output, "    movss xmm0, [rel Lfc%d]\n", idx);
        else
            fprintf(cg->output, "    movsd xmm0, [rel Lfc%d]\n", idx);
        node->result_type = node->decl_type;
        return;
    }
    if (node->type == AST_STRING_LITERAL) {
        /* Stage 14-03: register the literal in the per-translation-unit
         * string pool, assigning it the next `Lstr<N>` label, then emit
         * a PC-relative load of that label's address into rax. The
         * `.rodata` section is written once at the end of the unit
         * (see codegen_translation_unit).
         *
         * Stage 14-04: array-to-pointer decay. The literal's logical
         * type is `char[N+1]` but in an expression context it decays
         * to `char *` — set the result type accordingly so init,
         * assignment, comparison, and pointer arithmetic line up with
         * the same checks pointer locals receive. The byte payload
         * needed by the `.rodata` emitter is recovered from
         * `strlen(node->value)` since `full_type` no longer carries
         * the array length. */
        int idx = (int)cg->string_pool.len;
        vec_push(&cg->string_pool, &node);
        fprintf(cg->output, "    lea rax, [rel Lstr%d]\n", idx);
        node->result_type = TYPE_POINTER;
        node->full_type = type_pointer(type_char());
        return;
    }
    if (node->type == AST_VAR_REF) {
        LocalVar *lv = codegen_find_var(cg, node->value);
        if (lv) {
            /* Stage 13-03: array name in a value context decays to a
             * pointer to its element type. The value is the array's base
             * address (lea), not a load from the slot. Whole-array
             * assignment is still rejected by the AST_ASSIGNMENT path,
             * which checks the LHS name before reaching this code. */
            if (lv->kind == TYPE_ARRAY) {
                if (lv->is_static)
                    fprintf(cg->output, "    lea rax, [rel %s]\n", lv->static_label);
                else
                    fprintf(cg->output, "    lea rax, [rbp - %d]\n", lv->offset);
                node->result_type = TYPE_POINTER;
                node->full_type = type_pointer(lv->full_type->base);
                return;
            }
            /* Stage 109: float/double locals load into xmm0. */
            if (type_is_fp(lv->kind)) {
                if (lv->is_static)
                    emit_load_fp_global(cg, "", lv->static_label, lv->kind);
                else
                    emit_load_fp_local(cg, lv->offset, lv->kind);
                node->result_type = lv->kind;
                return;
            }
            if (lv->kind == TYPE_POINTER) {
                node->result_type = TYPE_POINTER;
                node->full_type = lv->full_type;
            } else {
                node->result_type = promote_kind(type_kind_from_size(lv->size));
                node->is_unsigned = lv->is_unsigned;
            }
            if (lv->is_static)
                emit_load_global(cg, "", lv->static_label, lv->size, lv->is_unsigned);
            else
                emit_load_local(cg, lv->offset, lv->size, lv->is_unsigned);
            return;
        }
        /* Stage 22-01: fall back to global table. */
        GlobalVar *gv = codegen_find_global(cg, node->value);
        if (!gv) {
            /* Stage 25-02: check if the name is a function designator. A
             * function name used as a value decays to a pointer to that
             * function type; emit its address with lea. */
            ASTNode *func_decl = codegen_find_function_decl(cg, node->value);
            if (func_decl) {
                fprintf(cg->output, "    lea rax, [rel %s%s]\n", sp(cg), node->value);
                node->result_type = TYPE_POINTER;
                node->full_type = build_func_designator_type(func_decl);
                return;
            }
            compile_error( "error: undeclared variable '%s'\n", node->value);
        }
        if (gv->kind == TYPE_ARRAY) {
            emit_global_addr(cg, gv, 0);
            node->result_type = TYPE_POINTER;
            node->full_type = type_pointer(gv->full_type->base);
            return;
        }
        /* Stage 109: float/double globals load into xmm0. */
        if (type_is_fp(gv->kind)) {
            emit_load_fp_global(cg, sp(cg), gv->name, gv->kind);
            node->result_type = gv->kind;
            return;
        }
        if (gv->kind == TYPE_POINTER) {
            node->result_type = TYPE_POINTER;
            node->full_type = gv->full_type;
        } else {
            node->result_type = promote_kind(type_kind_from_size(gv->size));
            node->is_unsigned = gv->is_unsigned;
        }
        emit_load_global(cg, sp(cg), gv->name, gv->size, gv->is_unsigned);
        return;
    }
    if (node->type == AST_ASSIGNMENT) {
        /* Stage 13-02: array-element assignment `a[i] = rhs`. Compute
         * the element address, stash it, evaluate the RHS, convert it
         * to the element type, and store through the address with the
         * element type's width. Mirrors the deref-LHS path. */
        if (node->child_count == 2 &&
            node->children[0]->type == AST_ARRAY_INDEX) {
            Type *element = emit_array_index_addr(cg, node->children[0]);
            /* Stage 82-02: reject write through a const-qualified element type
             * (e.g. s.p[i] = v where const char *p is a struct member). */
            if (element->is_const) {
                compile_error(
                        "error: assignment through pointer to const-qualified type\n");
            }
            int sz = type_size(element);
            /* Stage 92: struct/union array-element assignment — use sret address
             * of the RHS and block-copy into the element slot. */
            if (element->kind == TYPE_STRUCT || element->kind == TYPE_UNION) {
                fprintf(cg->output, "    push rax\n");
                cg->push_depth++;
                Type *st = emit_struct_addr(cg, node->children[1]);
                if (!st) {
                    compile_error(
                            "error: cannot assign non-struct/union to struct/union array element\n");
                }
                fprintf(cg->output, "    mov rsi, rax\n");
                fprintf(cg->output, "    pop rdi\n");
                cg->push_depth--;
                emit_struct_copy(cg, sz);
                node->result_type = element->kind;
                node->full_type = element;
                return;
            }
            /* Stage 114: float/double array-element assignment. */
            if (type_is_fp(element->kind)) {
                fprintf(cg->output, "    push rax\n");
                cg->push_depth++;
                codegen_expression(cg, node->children[1]);
                emit_fp_widen_if_needed(cg, node->children[1]->result_type, element->kind);
                fprintf(cg->output, "    pop rbx\n");
                cg->push_depth--;
                if (element->kind == TYPE_FLOAT)
                    fprintf(cg->output, "    movss [rbx], xmm0\n");
                else
                    fprintf(cg->output, "    movsd [rbx], xmm0\n");
                node->result_type = element->kind;
                return;
            }
            fprintf(cg->output, "    push rax\n");
            cg->push_depth++;
            codegen_expression(cg, node->children[1]);
            /* Stage 42: enforce pointer assignment rules for pointer-element arrays. */
            if (element->kind == TYPE_POINTER) {
                int rhs_is_null = is_null_pointer_constant(node->children[1]);
                TypeKind rhs_kind = node->children[1]->result_type;
                if (!rhs_is_null && rhs_kind != TYPE_POINTER) {
                    compile_error(
                            "error: assigning nonzero integer to pointer\n");
                }
                if (!rhs_is_null && rhs_kind == TYPE_POINTER &&
                    !pointer_types_assignable(element,
                                              node->children[1]->full_type)) {
                    compile_error(
                            "error: incompatible pointer type in array element assignment\n");
                }
            }
            emit_convert(cg, node->children[1]->result_type, element->kind);
            fprintf(cg->output, "    pop rbx\n");
            cg->push_depth--;
            switch (sz) {
            case 1: fprintf(cg->output, "    mov [rbx], al\n"); break;
            case 2: fprintf(cg->output, "    mov [rbx], ax\n"); break;
            case 8: fprintf(cg->output, "    mov [rbx], rax\n"); break;
            case 4:
            default: fprintf(cg->output, "    mov [rbx], eax\n"); break;
            }
            node->result_type = element->kind;
            if (element->kind == TYPE_POINTER) {
                node->full_type = element;
            }
            return;
        }
        /* Stage 31: struct member assignment via "." */
        if (node->child_count == 2 &&
            node->children[0]->type == AST_MEMBER_ACCESS) {
            StructField *f = emit_member_addr(cg, node->children[0]);
            /* Stage 82-01: reject assignment to a const-qualified member. */
            if (f->is_const) {
                compile_error(
                        "error: assignment to const member '%s'\n",
                        node->children[0]->value);
            }
            /* Stage 82-05: reject assignment when the base object is const. */
            if (member_base_is_const(cg, node->children[0])) {
                compile_error(
                        "error: assignment to member of const object\n");
            }
            /* Stage 134: bit-field write — read-modify-write into storage unit. */
            if (f->is_bitfield) {
                unsigned long mask = (f->bit_width >= 32) ? 0xFFFFFFFFUL
                                     : ((1UL << (unsigned)f->bit_width) - 1UL);
                unsigned long clear_mask = (~(mask << (unsigned)f->bit_offset)) & 0xFFFFFFFFUL;
                fprintf(cg->output, "    push rax\n");
                cg->push_depth++;
                codegen_expression(cg, node->children[1]);
                if (f->bit_width < 32)
                    fprintf(cg->output, "    and eax, %lu\n", mask);
                if (f->bit_offset > 0)
                    fprintf(cg->output, "    shl eax, %d\n", f->bit_offset);
                fprintf(cg->output, "    mov ecx, eax\n");
                fprintf(cg->output, "    pop rbx\n");
                cg->push_depth--;
                fprintf(cg->output, "    mov eax, [rbx]\n");
                fprintf(cg->output, "    and eax, %lu\n", clear_mask);
                fprintf(cg->output, "    or eax, ecx\n");
                fprintf(cg->output, "    mov [rbx], eax\n");
                /* Result of assignment: shift back and mask to get field value. */
                if (f->bit_offset > 0)
                    fprintf(cg->output, "    shr eax, %d\n", f->bit_offset);
                if (f->bit_width < 32)
                    fprintf(cg->output, "    and eax, %lu\n", mask);
                node->result_type = TYPE_INT;
                return;
            }
            int sz = f->full_type ? type_size(f->full_type) : 0;
            if (sz == 0) {
                switch (f->kind) {
                case TYPE_CHAR:  sz = 1; break;
                case TYPE_SHORT: sz = 2; break;
                case TYPE_LONG_LONG:
                case TYPE_UNSIGNED_LONG_LONG:
                case TYPE_LONG:
                case TYPE_POINTER: sz = 8; break;
                default: sz = 4; break;
                }
            }
            /* Stage 92: struct/union member-dot assignment — block-copy. */
            if (f->kind == TYPE_STRUCT || f->kind == TYPE_UNION) {
                fprintf(cg->output, "    push rax\n");
                cg->push_depth++;
                emit_struct_addr(cg, node->children[1]);
                fprintf(cg->output, "    mov rsi, rax\n");
                fprintf(cg->output, "    pop rdi\n");
                cg->push_depth--;
                emit_struct_copy(cg, sz);
                node->result_type = f->kind;
                node->full_type = f->full_type;
                return;
            }
            /* Stage 109: float/double member-dot assignment. */
            if (type_is_fp(f->kind)) {
                fprintf(cg->output, "    push rax\n");
                cg->push_depth++;
                codegen_expression(cg, node->children[1]);
                emit_fp_widen_if_needed(cg, node->children[1]->result_type, f->kind);
                fprintf(cg->output, "    pop rbx\n");
                cg->push_depth--;
                if (f->kind == TYPE_FLOAT)
                    fprintf(cg->output, "    movss [rbx], xmm0\n");
                else
                    fprintf(cg->output, "    movsd [rbx], xmm0\n");
                node->result_type = f->kind;
                return;
            }
            fprintf(cg->output, "    push rax\n");
            cg->push_depth++;
            codegen_expression(cg, node->children[1]);
            fprintf(cg->output, "    pop rbx\n");
            cg->push_depth--;
            switch (sz) {
            case 1: fprintf(cg->output, "    mov [rbx], al\n"); break;
            case 2: fprintf(cg->output, "    mov [rbx], ax\n"); break;
            case 8: fprintf(cg->output, "    mov [rbx], rax\n"); break;
            case 4:
            default: fprintf(cg->output, "    mov [rbx], eax\n"); break;
            }
            node->result_type = (f->kind == TYPE_POINTER) ? TYPE_POINTER
                                : promote_kind(f->kind);
            return;
        }
        /* Stage 31: struct member assignment via "->" */
        if (node->child_count == 2 &&
            node->children[0]->type == AST_ARROW_ACCESS) {
            StructField *f = emit_arrow_addr(cg, node->children[0]);
            /* Stage 82-01: reject assignment to a const-qualified member. */
            if (f->is_const) {
                compile_error(
                        "error: assignment to const member '%s'\n",
                        node->children[0]->value);
            }
            /* Stage 82-05: reject assignment when the pointer points to a
             * const-qualified struct/union (e.g. const struct S *p; p->x = 1). */
            {
                ASTNode *arrow_base = node->children[0]->children[0];
                if (arrow_base && arrow_base->type == AST_VAR_REF) {
                    LocalVar *plv = codegen_find_var(cg, arrow_base->value);
                    if (plv && plv->kind == TYPE_POINTER && plv->full_type &&
                        plv->full_type->base && plv->full_type->base->is_const) {
                        compile_error(
                                "error: assignment to member of const object\n");
                    }
                    if (!plv) {
                        GlobalVar *pgv = codegen_find_global(cg, arrow_base->value);
                        if (pgv && pgv->kind == TYPE_POINTER && pgv->full_type &&
                            pgv->full_type->base && pgv->full_type->base->is_const) {
                            compile_error(
                                    "error: assignment to member of const object\n");
                        }
                    }
                }
            }
            /* Stage 134: bit-field write via arrow — read-modify-write. */
            if (f->is_bitfield) {
                unsigned long mask = (f->bit_width >= 32) ? 0xFFFFFFFFUL
                                     : ((1UL << (unsigned)f->bit_width) - 1UL);
                unsigned long clear_mask = (~(mask << (unsigned)f->bit_offset)) & 0xFFFFFFFFUL;
                fprintf(cg->output, "    push rax\n");
                cg->push_depth++;
                codegen_expression(cg, node->children[1]);
                if (f->bit_width < 32)
                    fprintf(cg->output, "    and eax, %lu\n", mask);
                if (f->bit_offset > 0)
                    fprintf(cg->output, "    shl eax, %d\n", f->bit_offset);
                fprintf(cg->output, "    mov ecx, eax\n");
                fprintf(cg->output, "    pop rbx\n");
                cg->push_depth--;
                fprintf(cg->output, "    mov eax, [rbx]\n");
                fprintf(cg->output, "    and eax, %lu\n", clear_mask);
                fprintf(cg->output, "    or eax, ecx\n");
                fprintf(cg->output, "    mov [rbx], eax\n");
                if (f->bit_offset > 0)
                    fprintf(cg->output, "    shr eax, %d\n", f->bit_offset);
                if (f->bit_width < 32)
                    fprintf(cg->output, "    and eax, %lu\n", mask);
                node->result_type = TYPE_INT;
                return;
            }
            int sz = f->full_type ? type_size(f->full_type) : 0;
            if (sz == 0) {
                switch (f->kind) {
                case TYPE_CHAR:  sz = 1; break;
                case TYPE_SHORT: sz = 2; break;
                case TYPE_LONG_LONG:
                case TYPE_UNSIGNED_LONG_LONG:
                case TYPE_LONG:
                case TYPE_POINTER: sz = 8; break;
                default: sz = 4; break;
                }
            }
            /* Stage 92: struct/union member-arrow assignment — block-copy. */
            if (f->kind == TYPE_STRUCT || f->kind == TYPE_UNION) {
                fprintf(cg->output, "    push rax\n");
                cg->push_depth++;
                emit_struct_addr(cg, node->children[1]);
                fprintf(cg->output, "    mov rsi, rax\n");
                fprintf(cg->output, "    pop rdi\n");
                cg->push_depth--;
                emit_struct_copy(cg, sz);
                node->result_type = f->kind;
                node->full_type = f->full_type;
                return;
            }
            /* Stage 109: float/double member-arrow assignment. */
            if (type_is_fp(f->kind)) {
                fprintf(cg->output, "    push rax\n");
                cg->push_depth++;
                codegen_expression(cg, node->children[1]);
                emit_fp_widen_if_needed(cg, node->children[1]->result_type, f->kind);
                fprintf(cg->output, "    pop rbx\n");
                cg->push_depth--;
                if (f->kind == TYPE_FLOAT)
                    fprintf(cg->output, "    movss [rbx], xmm0\n");
                else
                    fprintf(cg->output, "    movsd [rbx], xmm0\n");
                node->result_type = f->kind;
                return;
            }
            fprintf(cg->output, "    push rax\n");
            cg->push_depth++;
            codegen_expression(cg, node->children[1]);
            fprintf(cg->output, "    pop rbx\n");
            cg->push_depth--;
            switch (sz) {
            case 1: fprintf(cg->output, "    mov [rbx], al\n"); break;
            case 2: fprintf(cg->output, "    mov [rbx], ax\n"); break;
            case 8: fprintf(cg->output, "    mov [rbx], rax\n"); break;
            case 4:
            default: fprintf(cg->output, "    mov [rbx], eax\n"); break;
            }
            node->result_type = (f->kind == TYPE_POINTER) ? TYPE_POINTER
                                : promote_kind(f->kind);
            return;
        }
        /* Stage 12-03: deref-LHS assignment uses a different shape —
         * two children [AST_DEREF, RHS] and no `value`. Take the
         * pointer-store path: evaluate the pointer to an address,
         * stash it on the stack, evaluate the RHS, convert it to the
         * pointed-to base type, and store through the address with
         * the base type's width. */
        if (node->child_count == 2 &&
            node->children[0]->type == AST_DEREF) {
            ASTNode *deref = node->children[0];
            codegen_expression(cg, deref->children[0]);
            Type *operand_type = deref->children[0]->full_type;
            if (!operand_type || operand_type->kind != TYPE_POINTER) {
                compile_error( "error: cannot dereference non-pointer value\n");
            }
            Type *base = operand_type->base;
            /* Stage 66: reject assignment through a pointer-to-const type. */
            if (base && base->is_const) {
                compile_error(
                        "error: assignment through pointer to const-qualified type\n");
            }
            int sz = type_size(base);
            /* Stage 92: struct/union deref-assignment — block-copy. */
            if (base->kind == TYPE_STRUCT || base->kind == TYPE_UNION) {
                fprintf(cg->output, "    push rax\n");
                cg->push_depth++;
                emit_struct_addr(cg, node->children[1]);
                fprintf(cg->output, "    mov rsi, rax\n");
                fprintf(cg->output, "    pop rdi\n");
                cg->push_depth--;
                emit_struct_copy(cg, sz);
                node->result_type = base->kind;
                node->full_type = base;
                return;
            }
            fprintf(cg->output, "    push rax\n");
            cg->push_depth++;
            codegen_expression(cg, node->children[1]);
            emit_convert(cg, node->children[1]->result_type, base->kind);
            fprintf(cg->output, "    pop rbx\n");
            cg->push_depth--;
            switch (sz) {
            case 1: fprintf(cg->output, "    mov [rbx], al\n"); break;
            case 2: fprintf(cg->output, "    mov [rbx], ax\n"); break;
            case 8: fprintf(cg->output, "    mov [rbx], rax\n"); break;
            case 4:
            default: fprintf(cg->output, "    mov [rbx], eax\n"); break;
            }
            node->result_type = base->kind;
            if (base->kind == TYPE_POINTER) {
                node->full_type = base;
            }
            return;
        }
        LocalVar *lv = codegen_find_var(cg, node->value);
        if (lv) {
            /* Stage 13-01: arrays are not assignable. */
            if (lv->kind == TYPE_ARRAY) {
                compile_error( "error: arrays are not assignable\n");
            }
            /* Stage 39: reject assignment to a const-qualified variable. */
            if (lv->is_const) {
                compile_error(
                        "error: assignment to const variable '%s'\n", lv->name);
            }
            /* Stage 33/72: struct/union-to-struct/union assignment — byte copy. */
            if ((lv->kind == TYPE_STRUCT || lv->kind == TYPE_UNION) && lv->full_type) {
                if (node->child_count < 1) {
                    compile_error( "error: %s assignment requires a %s value\n",
                            type_kind_name(lv->kind), type_kind_name(lv->kind));
                }
                if (node->children[0]->type == AST_VAR_REF &&
                    codegen_find_var(cg, node->children[0]->value)) {
                    LocalVar *src = codegen_find_var(cg, node->children[0]->value);
                    if (src->kind != lv->kind || !src->full_type) {
                        compile_error( "error: cannot assign non-%s to %s '%s'\n",
                                type_kind_name(lv->kind), type_kind_name(lv->kind), lv->name);
                    }
                    if (src->full_type != lv->full_type) {
                        compile_error( "error: incompatible %s types in assignment to '%s'\n",
                                type_kind_name(lv->kind), lv->name);
                    }
                    int sz = lv->full_type->size;
                    for (int b = 0; b < sz; b++) {
                        fprintf(cg->output, "    movzx eax, byte [rbp - %d]\n", src->offset - b);
                        fprintf(cg->output, "    mov [rbp - %d], al\n", lv->offset - b);
                    }
                } else {
                    /* Stage 91-01: source is a struct rvalue (function call,
                     * member, dereference, global, ...). Materialize its
                     * address and block-copy into the destination slot. */
                    Type *st = emit_struct_addr(cg, node->children[0]);
                    if (!st || st != lv->full_type) {
                        compile_error( "error: incompatible %s types in assignment to '%s'\n",
                                type_kind_name(lv->kind), lv->name);
                    }
                    fprintf(cg->output, "    mov rsi, rax\n");
                    fprintf(cg->output, "    lea rdi, [rbp - %d]\n", lv->offset);
                    emit_struct_copy(cg, lv->full_type->size);
                }
                node->result_type = lv->kind;
                node->full_type = lv->full_type;
                return;
            }
            /* Stage 109: float/double local assignment. */
            if (type_is_fp(lv->kind)) {
                codegen_expression(cg, node->children[0]);
                emit_fp_widen_if_needed(cg, node->children[0]->result_type, lv->kind);
                if (lv->is_static)
                    emit_store_fp_global(cg, "", lv->static_label, lv->kind);
                else
                    emit_store_fp_local(cg, lv->offset, lv->kind);
                node->result_type = lv->kind;
                return;
            }
            /* Stage 38: reject assigning a void function call result. */
            if (node->children[0]->type == AST_FUNCTION_CALL &&
                node->children[0]->decl_type == TYPE_VOID) {
                compile_error(
                        "error: cannot use void function result in assignment to '%s'\n",
                        lv->name);
            }
            codegen_expression(cg, node->children[0]);
            /* Stage 25-02: when the LHS is a function pointer, verify
             * the RHS carries a compatible function pointer type. */
            if (lv->kind == TYPE_POINTER && lv->full_type && lv->full_type->base &&
                lv->full_type->base->kind == TYPE_FUNCTION) {
                Type *rhs_type = node->children[0]->full_type;
                if (!rhs_type || rhs_type->kind != TYPE_POINTER || !rhs_type->base ||
                    rhs_type->base->kind != TYPE_FUNCTION ||
                    !func_ptr_types_equal_cg(lv->full_type, rhs_type)) {
                    compile_error(
                            "error: incompatible function pointer type in assignment to '%s'\n",
                            lv->name);
                }
            }
            /* Stage 66: warn when assigning a const-pointee pointer to a
             * non-const-pointee pointer (discards the const qualifier). */
            if (lv->kind == TYPE_POINTER && lv->full_type && lv->full_type->base &&
                !is_null_pointer_constant(node->children[0])) {
                Type *rhs_full = node->children[0]->full_type;
                if (rhs_full && rhs_full->kind == TYPE_POINTER && rhs_full->base &&
                    rhs_full->base->is_const && !lv->full_type->base->is_const) {
                    codegen_warn_const_discard(cg, "assignment to", lv->name);
                }
            }
            /* Pointer RHS values are already in full rax — skip the
             * 32-to-64 sign-extend that integer values would need. */
            int rhs_is_long = (node->children[0]->result_type == TYPE_LONG ||
                               node->children[0]->result_type == TYPE_LONG_LONG ||
                               node->children[0]->result_type == TYPE_UNSIGNED_LONG_LONG ||
                               node->children[0]->result_type == TYPE_POINTER);
            /* Stage 63: _Bool assignment normalizes any nonzero value to 1. */
            if (lv->kind == TYPE_BOOL)
                emit_bool_normalize(cg, rhs_is_long);
            if (lv->is_static)
                emit_store_global(cg, "", lv->static_label, lv->size, rhs_is_long);
            else
                emit_store_local(cg, lv->offset, lv->size, rhs_is_long);
            if (lv->kind == TYPE_POINTER) {
                node->result_type = TYPE_POINTER;
                node->full_type = lv->full_type;
            } else {
                node->result_type = type_kind_from_size(lv->size);
            }
            return;
        }
        /* Stage 22-01: fall back to global table. */
        GlobalVar *gv = codegen_find_global(cg, node->value);
        if (!gv) {
            compile_error( "error: undeclared variable '%s'\n", node->value);
        }
        if (gv->kind == TYPE_ARRAY) {
            compile_error( "error: arrays are not assignable\n");
        }
        /* Stage 39: reject assignment to a const-qualified global. */
        if (gv->is_const) {
            compile_error(
                    "error: assignment to const variable '%s'\n", gv->name);
        }
        /* Stage 109: float/double global assignment. */
        if (type_is_fp(gv->kind)) {
            codegen_expression(cg, node->children[0]);
            emit_fp_widen_if_needed(cg, node->children[0]->result_type, gv->kind);
            emit_store_fp_global(cg, sp(cg), gv->name, gv->kind);
            node->result_type = gv->kind;
            return;
        }
        /* Stage 38: reject assigning a void function call result. */
        if (node->children[0]->type == AST_FUNCTION_CALL &&
            node->children[0]->decl_type == TYPE_VOID) {
            compile_error(
                    "error: cannot use void function result in assignment to '%s'\n",
                    gv->name);
        }
        codegen_expression(cg, node->children[0]);
        /* Stage 25-02: same function pointer type check for global LHS. */
        if (gv->kind == TYPE_POINTER && gv->full_type && gv->full_type->base &&
            gv->full_type->base->kind == TYPE_FUNCTION) {
            Type *rhs_type = node->children[0]->full_type;
            if (!rhs_type || rhs_type->kind != TYPE_POINTER || !rhs_type->base ||
                rhs_type->base->kind != TYPE_FUNCTION ||
                !func_ptr_types_equal_cg(gv->full_type, rhs_type)) {
                compile_error(
                        "error: incompatible function pointer type in assignment to '%s'\n",
                        gv->name);
            }
        }
        /* Stage 66: warn when global pointer assignment discards const. */
        if (gv->kind == TYPE_POINTER && gv->full_type && gv->full_type->base &&
            !is_null_pointer_constant(node->children[0])) {
            Type *rhs_full = node->children[0]->full_type;
            if (rhs_full && rhs_full->kind == TYPE_POINTER && rhs_full->base &&
                rhs_full->base->is_const && !gv->full_type->base->is_const) {
                codegen_warn_const_discard(cg, "assignment to", gv->name);
            }
        }
        int rhs_is_long_g = (node->children[0]->result_type == TYPE_LONG ||
                             node->children[0]->result_type == TYPE_LONG_LONG ||
                             node->children[0]->result_type == TYPE_UNSIGNED_LONG_LONG ||
                             node->children[0]->result_type == TYPE_POINTER);
        /* Stage 63: _Bool assignment normalizes any nonzero value to 1. */
        if (gv->kind == TYPE_BOOL)
            emit_bool_normalize(cg, rhs_is_long_g);
        emit_store_global(cg, sp(cg), gv->name, gv->size, rhs_is_long_g);
        if (gv->kind == TYPE_POINTER) {
            node->result_type = TYPE_POINTER;
            node->full_type = gv->full_type;
        } else {
            node->result_type = type_kind_from_size(gv->size);
        }
        return;
    }
    if (node->type == AST_ADDR_OF) {
        /* Operand is AST_VAR_REF, AST_ARRAY_INDEX, AST_MEMBER_ACCESS,
         * or AST_ARROW_ACCESS (parser-enforced).
         * For a var-ref, take the variable's address with `lea`. For
         * an array subscript, reuse the array-index address helper:
         * `&a[i]` evaluates `a + i * sizeof(*a)` without loading
         * through it. For member/arrow access, delegate to the existing
         * emit_member_addr / emit_arrow_addr helpers which leave the
         * field address in rax. */
        ASTNode *operand = node->children[0];
        if (operand->type == AST_ARRAY_INDEX) {
            Type *element = emit_array_index_addr(cg, operand);
            node->result_type = TYPE_POINTER;
            node->full_type = type_pointer(element);
            return;
        }
        /* Stage 98: &(T){...} — evaluate the compound literal to materialise
         * it on the stack, then return its address.  Structs/arrays already
         * leave the address in rax; scalars leave the value, so emit lea. */
        if (operand->type == AST_COMPOUND_LITERAL) {
            codegen_expression(cg, operand);
            Type *base_type;
            if (operand->decl_type == TYPE_STRUCT || operand->decl_type == TYPE_UNION ||
                operand->decl_type == TYPE_ARRAY) {
                /* rax already holds the address; full_type is pointer-to-element */
                base_type = operand->full_type ? operand->full_type->base : type_int();
            } else {
                /* rax holds the value — emit lea to get the address */
                fprintf(cg->output, "    lea rax, [rbp - %d]\n", operand->byte_length);
                base_type = operand->full_type ? operand->full_type
                                               : type_from_kind(operand->decl_type);
            }
            node->result_type = TYPE_POINTER;
            node->full_type = type_pointer(base_type);
            return;
        }
        /* Stage 91: &s.member — member access via dot. */
        if (operand->type == AST_MEMBER_ACCESS) {
            StructField *f = emit_member_addr(cg, operand);
            node->result_type = TYPE_POINTER;
            node->full_type = type_pointer(struct_field_type(f));
            return;
        }
        /* Stage 91: &p->member — member access via arrow. */
        if (operand->type == AST_ARROW_ACCESS) {
            StructField *f = emit_arrow_addr(cg, operand);
            node->result_type = TYPE_POINTER;
            node->full_type = type_pointer(struct_field_type(f));
            return;
        }
        LocalVar *lv = codegen_find_var(cg, operand->value);
        if (lv) {
            if (lv->is_register) {
                compile_error(
                    "error: cannot take address of register variable '%s'\n",
                    lv->name);
            }
            if (lv->is_static)
                fprintf(cg->output, "    lea rax, [rel %s]\n", lv->static_label);
            else
                fprintf(cg->output, "    lea rax, [rbp - %d]\n", lv->offset);
            node->result_type = TYPE_POINTER;
            node->full_type = type_pointer(local_var_type(lv));
            return;
        }
        GlobalVar *gv = codegen_find_global(cg, operand->value);
        if (!gv) {
            compile_error( "error: undeclared variable '%s'\n", operand->value);
        }
        emit_global_addr(cg, gv, 0);
        node->result_type = TYPE_POINTER;
        node->full_type = type_pointer(global_var_type(gv));
        return;
    }
    if (node->type == AST_DEREF) {
        /* Evaluate the pointer expression — its value (the address)
         * lands in rax. Operand must be of pointer type; load through
         * the address using the base type's width. */
        codegen_expression(cg, node->children[0]);
        Type *operand_type = node->children[0]->full_type;
        if (!operand_type || operand_type->kind != TYPE_POINTER) {
            compile_error( "error: cannot dereference non-pointer value\n");
        }
        Type *base = operand_type->base;
        /* Stage 38: reject dereferencing a void pointer. */
        if (base->kind == TYPE_VOID) {
            compile_error( "error: cannot dereference void pointer\n");
        }
        /* Stage 25-03: dereferencing a function pointer is an identity —
         * the address already in rax is the callable value; no memory
         * load.  The result type is TYPE_POINTER so the indirect-call
         * handler can validate it as a function pointer. */
        if (base->kind == TYPE_FUNCTION) {
            node->result_type = TYPE_POINTER;
            node->full_type = operand_type;
            return;
        }
        int sz = type_size(base);
        switch (sz) {
        case 1: fprintf(cg->output, "    movsx eax, byte [rax]\n"); break;
        case 2: fprintf(cg->output, "    movsx eax, word [rax]\n"); break;
        case 8: fprintf(cg->output, "    mov rax, [rax]\n"); break;
        case 4:
        default: fprintf(cg->output, "    mov eax, [rax]\n"); break;
        }
        node->result_type = base->kind;
        if (base->kind == TYPE_POINTER) {
            node->full_type = base;
        }
        return;
    }
    if (node->type == AST_ARRAY_INDEX) {
        /* Stage 13-02: array subscript read. Compute the element's
         * address and load through it using the element type's width.
         * The result is the element value, sign-extended into eax/rax
         * for char/short and loaded directly for int/long/pointer.
         * Stage 86: when the element type is itself TYPE_ARRAY (e.g. A[i]
         * where A is int[M][N]), decay to a pointer to the first element
         * of the inner array — rax already holds the sub-array's address.
         * Stage 114: float/double elements load into xmm0 via movss/movsd. */
        Type *element = emit_array_index_addr(cg, node);
        if (element->kind == TYPE_ARRAY) {
            node->result_type = TYPE_POINTER;
            node->full_type = type_pointer(element->base);
            return;
        }
        if (type_is_fp(element->kind)) {
            if (element->kind == TYPE_FLOAT)
                fprintf(cg->output, "    movss xmm0, [rax]\n");
            else
                fprintf(cg->output, "    movsd xmm0, [rax]\n");
            node->result_type = element->kind;
            return;
        }
        int sz = type_size(element);
        switch (sz) {
        case 1: fprintf(cg->output, "    movsx eax, byte [rax]\n"); break;
        case 2: fprintf(cg->output, "    movsx eax, word [rax]\n"); break;
        case 8: fprintf(cg->output, "    mov rax, [rax]\n"); break;
        case 4:
        default: fprintf(cg->output, "    mov eax, [rax]\n"); break;
        }
        node->result_type = element->kind;
        if (element->kind == TYPE_POINTER) {
            node->full_type = element;
        }
        return;
    }
    if (node->type == AST_MEMBER_ACCESS) {
        StructField *f = emit_member_addr(cg, node);
        /* Stage 134: bit-field rvalue — load storage unit, shift right, mask. */
        if (f->is_bitfield) {
            unsigned long mask = (f->bit_width >= 32) ? 0xFFFFFFFFUL
                                 : ((1UL << (unsigned)f->bit_width) - 1UL);
            fprintf(cg->output, "    mov eax, [rax]\n");
            if (f->bit_offset > 0)
                fprintf(cg->output, "    shr eax, %d\n", f->bit_offset);
            if (f->bit_width < 32)
                fprintf(cg->output, "    and eax, %lu\n", mask);
            node->result_type = TYPE_INT;
            return;
        }
        /* Stage 85: an array-typed member decays to a pointer to its first
         * element in a value context. emit_member_addr already left the
         * field's address in rax — that address is the decayed pointer, so
         * skip the load and report a pointer result type. */
        if (f->kind == TYPE_ARRAY && f->full_type && f->full_type->base) {
            node->result_type = TYPE_POINTER;
            node->full_type = type_pointer(f->full_type->base);
            return;
        }
        /* Stage 117: FP fields must load into xmm0, not integer registers. */
        if (f->kind == TYPE_FLOAT) {
            fprintf(cg->output, "    movss xmm0, [rax]\n");
            node->result_type = TYPE_FLOAT;
            return;
        }
        if (f->kind == TYPE_DOUBLE) {
            fprintf(cg->output, "    movsd xmm0, [rax]\n");
            node->result_type = TYPE_DOUBLE;
            return;
        }
        int sz = type_size(f->full_type ? f->full_type : NULL);
        if (sz == 0) {
            /* scalar field — derive size from kind */
            switch (f->kind) {
            case TYPE_CHAR:  sz = 1; break;
            case TYPE_SHORT: sz = 2; break;
            case TYPE_LONG_LONG:
            case TYPE_UNSIGNED_LONG_LONG:
            case TYPE_LONG:
            case TYPE_POINTER: sz = 8; break;
            default: sz = 4; break;
            }
        }
        switch (sz) {
        case 1: fprintf(cg->output, "    movsx eax, byte [rax]\n"); break;
        case 2: fprintf(cg->output, "    movsx eax, word [rax]\n"); break;
        case 8: fprintf(cg->output, "    mov rax, [rax]\n"); break;
        case 4:
        default: fprintf(cg->output, "    mov eax, [rax]\n"); break;
        }
        node->result_type = (f->kind == TYPE_POINTER) ? TYPE_POINTER
                            : promote_kind(f->kind);
        if (f->kind == TYPE_POINTER) node->full_type = f->full_type;
        return;
    }
    if (node->type == AST_ARROW_ACCESS) {
        StructField *f = emit_arrow_addr(cg, node);
        /* Stage 134: bit-field rvalue — load storage unit, shift right, mask. */
        if (f->is_bitfield) {
            unsigned long mask = (f->bit_width >= 32) ? 0xFFFFFFFFUL
                                 : ((1UL << (unsigned)f->bit_width) - 1UL);
            fprintf(cg->output, "    mov eax, [rax]\n");
            if (f->bit_offset > 0)
                fprintf(cg->output, "    shr eax, %d\n", f->bit_offset);
            if (f->bit_width < 32)
                fprintf(cg->output, "    and eax, %lu\n", mask);
            node->result_type = TYPE_INT;
            return;
        }
        /* Stage 85: array-typed member decays to a pointer to its first
         * element. emit_arrow_addr left the field's address in rax. */
        if (f->kind == TYPE_ARRAY && f->full_type && f->full_type->base) {
            node->result_type = TYPE_POINTER;
            node->full_type = type_pointer(f->full_type->base);
            return;
        }
        /* Stage 117: FP fields must load into xmm0, not integer registers. */
        if (f->kind == TYPE_FLOAT) {
            fprintf(cg->output, "    movss xmm0, [rax]\n");
            node->result_type = TYPE_FLOAT;
            return;
        }
        if (f->kind == TYPE_DOUBLE) {
            fprintf(cg->output, "    movsd xmm0, [rax]\n");
            node->result_type = TYPE_DOUBLE;
            return;
        }
        int sz = f->full_type ? type_size(f->full_type) : 0;
        if (sz == 0) {
            switch (f->kind) {
            case TYPE_CHAR:  sz = 1; break;
            case TYPE_SHORT: sz = 2; break;
            case TYPE_LONG_LONG:
            case TYPE_UNSIGNED_LONG_LONG:
            case TYPE_LONG:
            case TYPE_POINTER: sz = 8; break;
            default: sz = 4; break;
            }
        }
        switch (sz) {
        case 1: fprintf(cg->output, "    movsx eax, byte [rax]\n"); break;
        case 2: fprintf(cg->output, "    movsx eax, word [rax]\n"); break;
        case 8: fprintf(cg->output, "    mov rax, [rax]\n"); break;
        case 4:
        default: fprintf(cg->output, "    mov eax, [rax]\n"); break;
        }
        node->result_type = (f->kind == TYPE_POINTER) ? TYPE_POINTER
                            : promote_kind(f->kind);
        if (f->kind == TYPE_POINTER) node->full_type = f->full_type;
        return;
    }
    if (node->type == AST_SIZEOF_TYPE) {
        int sz;
        /* Stage 86: TYPE_ARRAY uses full_type->size (total byte count).
         * Also handles struct/union and the scalar cases. */
        if ((node->decl_type == TYPE_STRUCT || node->decl_type == TYPE_UNION ||
             node->decl_type == TYPE_ARRAY) && node->full_type) {
            if ((node->decl_type == TYPE_STRUCT || node->decl_type == TYPE_UNION) &&
                node->full_type->size == 0) {
                compile_error( "error: sizeof applied to incomplete %s type\n",
                        type_kind_name(node->decl_type));
            }
            sz = node->full_type->size;
        } else {
            switch (node->decl_type) {
            case TYPE_BOOL:               sz = 1; break;
            case TYPE_CHAR:               sz = 1; break;
            case TYPE_SHORT:              sz = 2; break;
            case TYPE_LONG:               sz = 8; break;
            case TYPE_LONG_LONG:          sz = 8; break;
            case TYPE_UNSIGNED_LONG_LONG: sz = 8; break;
            case TYPE_POINTER:            sz = 8; break;
            default:                      sz = 4; break; /* TYPE_INT */
            }
        }
        fprintf(cg->output, "    mov rax, %d\n", sz);
        node->result_type = TYPE_LONG;
        node->is_unsigned = 1; /* sizeof yields unsigned size_t (C99 §6.5.3.4) */
        return;
    }
    if (node->type == AST_SIZEOF_EXPR) {
        ASTNode *child = node->children[0];
        node->is_unsigned = 1; /* sizeof yields unsigned size_t (C99 §6.5.3.4) */
        if (child->type == AST_VAR_REF) {
            LocalVar *lv = codegen_find_var(cg, child->value);
            if (lv && lv->kind == TYPE_ARRAY && lv->full_type) {
                fprintf(cg->output, "    mov rax, %d\n", lv->full_type->size);
                node->result_type = TYPE_LONG;
                return;
            }
            if (lv && (lv->kind == TYPE_STRUCT || lv->kind == TYPE_UNION) &&
                lv->full_type) {
                fprintf(cg->output, "    mov rax, %d\n", lv->full_type->size);
                node->result_type = TYPE_LONG;
                return;
            }
            if (!lv) {
                GlobalVar *gv = codegen_find_global(cg, child->value);
                if (gv && gv->kind == TYPE_ARRAY && gv->full_type) {
                    fprintf(cg->output, "    mov rax, %d\n", gv->full_type->size);
                    node->result_type = TYPE_LONG;
                    return;
                }
                if (gv && (gv->kind == TYPE_STRUCT || gv->kind == TYPE_UNION) &&
                    gv->full_type) {
                    fprintf(cg->output, "    mov rax, %d\n", gv->full_type->size);
                    node->result_type = TYPE_LONG;
                    return;
                }
            }
        }
        /* sizeof("literal") = strlen + 1 for the null terminator. */
        if (child->type == AST_STRING_LITERAL) {
            fprintf(cg->output, "    mov rax, %d\n", (int)strlen(child->value) + 1);
            node->result_type = TYPE_LONG;
            return;
        }
        /* Stage 86: sizeof(expr[i]) where the element type is itself an array
         * (e.g. sizeof(s.table[0]) where table is int[4][8] → 32). */
        if (child->type == AST_ARRAY_INDEX) {
            Type *elem_type = get_subscript_element_type(cg, child);
            if (elem_type) {
                fprintf(cg->output, "    mov rax, %d\n", elem_type->size);
                node->result_type = TYPE_LONG;
                return;
            }
        }
        /* Stage 92: sizeof(ptr->field) or sizeof(obj.field) where the field
         * is an array, struct, or union — must use full_type->size. */
        if (child->type == AST_ARROW_ACCESS && child->child_count > 0 &&
            child->children[0]->type == AST_VAR_REF) {
            LocalVar *lv = codegen_find_var(cg, child->children[0]->value);
            if (lv && lv->kind == TYPE_POINTER && lv->full_type && lv->full_type->base) {
                StructField *f = find_struct_field(lv->full_type->base, child->value);
                if (f && f->full_type &&
                    (f->kind == TYPE_ARRAY || f->kind == TYPE_STRUCT || f->kind == TYPE_UNION)) {
                    fprintf(cg->output, "    mov rax, %d\n", f->full_type->size);
                    node->result_type = TYPE_LONG;
                    return;
                }
            }
        }
        if (child->type == AST_MEMBER_ACCESS && child->child_count > 0 &&
            child->children[0]->type == AST_VAR_REF) {
            LocalVar *lv = codegen_find_var(cg, child->children[0]->value);
            if (lv && (lv->kind == TYPE_STRUCT || lv->kind == TYPE_UNION) && lv->full_type) {
                StructField *f = find_struct_field(lv->full_type, child->value);
                if (f && f->full_type &&
                    (f->kind == TYPE_ARRAY || f->kind == TYPE_STRUCT || f->kind == TYPE_UNION)) {
                    fprintf(cg->output, "    mov rax, %d\n", f->full_type->size);
                    node->result_type = TYPE_LONG;
                    return;
                }
            }
        }
        /* Stage 92: sizeof(arr[i].field) where the element is a struct/union
         * and the field is an array, struct, or union. */
        if (child->type == AST_MEMBER_ACCESS && child->child_count > 0 &&
            child->children[0]->type == AST_ARRAY_INDEX &&
            child->children[0]->child_count > 0 &&
            child->children[0]->children[0]->type == AST_VAR_REF) {
            const char *arr_name = child->children[0]->children[0]->value;
            LocalVar *lv = codegen_find_var(cg, arr_name);
            Type *elem_type = NULL;
            if (lv && (lv->kind == TYPE_ARRAY || lv->kind == TYPE_POINTER) &&
                lv->full_type && lv->full_type->base &&
                (lv->full_type->base->kind == TYPE_STRUCT ||
                 lv->full_type->base->kind == TYPE_UNION)) {
                elem_type = lv->full_type->base;
            }
            if (elem_type) {
                StructField *f = find_struct_field(elem_type, child->value);
                if (f && f->full_type &&
                    (f->kind == TYPE_ARRAY || f->kind == TYPE_STRUCT || f->kind == TYPE_UNION)) {
                    fprintf(cg->output, "    mov rax, %d\n", f->full_type->size);
                    node->result_type = TYPE_LONG;
                    return;
                }
            }
        }
        /* Stage 160: sizeof(((T*)expr)->field) where base has a cast full_type. */
        if (child->type == AST_ARROW_ACCESS && child->child_count > 0 &&
            child->children[0]->full_type != NULL &&
            child->children[0]->full_type->kind == TYPE_POINTER &&
            child->children[0]->full_type->base != NULL) {
            StructField *sf = find_struct_field(
                child->children[0]->full_type->base, child->value);
            if (sf) {
                int fsz;
                if (sf->full_type) {
                    fsz = sf->full_type->size;
                } else {
                    TypeKind fk = sf->kind;
                    if (fk == TYPE_POINTER || fk == TYPE_LONG ||
                        fk == TYPE_LONG_LONG || fk == TYPE_UNSIGNED_LONG_LONG ||
                        fk == TYPE_DOUBLE)
                        fsz = 8;
                    else if (fk == TYPE_SHORT)
                        fsz = 2;
                    else if (fk == TYPE_CHAR || fk == TYPE_BOOL)
                        fsz = 1;
                    else
                        fsz = 4;
                }
                fprintf(cg->output, "    mov rax, %d\n", fsz);
                node->result_type = TYPE_LONG;
                return;
            }
        }
        {
            TypeKind kind = sizeof_type_of_expr(cg, child);
            int sz;
            switch (kind) {
            case TYPE_CHAR:               sz = 1; break;
            case TYPE_SHORT:              sz = 2; break;
            case TYPE_LONG:               sz = 8; break;
            case TYPE_LONG_LONG:          sz = 8; break;
            case TYPE_UNSIGNED_LONG_LONG: sz = 8; break;
            case TYPE_POINTER:            sz = 8; break;
            default:                      sz = 4; break; /* TYPE_INT */
            }
            fprintf(cg->output, "    mov rax, %d\n", sz);
            node->result_type = TYPE_LONG;
            return;
        }
    }
    if (node->type == AST_UNARY_OP) {
        codegen_expression(cg, node->children[0]);
        const char *op = node->value;
        /* Stage 110: FP unary minus — toggle sign bit via XOR with mask. */
        if (strcmp(op, "-") == 0 && type_is_fp(node->children[0]->result_type)) {
            TypeKind ft = node->children[0]->result_type;
            if (ft == TYPE_FLOAT) {
                cg->fp_sign_mask_f32_emitted = 1;
                fprintf(cg->output, "    xorps xmm0, [rel Lfp_smask_f32]\n");
            } else {
                cg->fp_sign_mask_f64_emitted = 1;
                fprintf(cg->output, "    xorpd xmm0, [rel Lfp_smask_f64]\n");
            }
            node->result_type = ft;
            return;
        }
        /* Stage 110: FP unary plus is a no-op; convert to double if needed.
         * Result is a widening to double if the operand is float (C99 doesn't
         * widen here; unary + just preserves type). */
        if (strcmp(op, "+") == 0 && type_is_fp(node->children[0]->result_type)) {
            node->result_type = node->children[0]->result_type;
            return;
        }
        /* Stage 111: FP logical NOT — !fp is 1 if value is zero (and not NaN). */
        if (strcmp(op, "!") == 0 && type_is_fp(node->children[0]->result_type)) {
            TypeKind ft = node->children[0]->result_type;
            int use_double = (ft == TYPE_DOUBLE);
            if (use_double) {
                fprintf(cg->output, "    xorpd xmm1, xmm1\n");
                fprintf(cg->output, "    ucomisd xmm0, xmm1\n");
            } else {
                fprintf(cg->output, "    xorps xmm1, xmm1\n");
                fprintf(cg->output, "    ucomiss xmm0, xmm1\n");
            }
            fprintf(cg->output, "    sete al\n");
            fprintf(cg->output, "    setnp cl\n");
            fprintf(cg->output, "    and al, cl\n");
            fprintf(cg->output, "    movzx rax, al\n");
            node->result_type = TYPE_INT;
            return;
        }
        if (strcmp(op, "-") == 0) {
            TypeKind ot = promote_kind(node->children[0]->result_type);
            if (ot == TYPE_LONG) {
                fprintf(cg->output, "    neg rax\n");
            } else {
                fprintf(cg->output, "    neg eax\n");
            }
            node->result_type = ot;
        } else if (strcmp(op, "!") == 0) {
            TypeKind ct = node->children[0]->result_type;
            if (ct == TYPE_LONG || ct == TYPE_POINTER) {
                fprintf(cg->output, "    cmp rax, 0\n");
            } else {
                fprintf(cg->output, "    cmp eax, 0\n");
            }
            fprintf(cg->output, "    sete al\n");
            fprintf(cg->output, "    movzx eax, al\n");
            node->result_type = TYPE_INT;
        } else if (strcmp(op, "~") == 0) {
            if (node->children[0]->result_type == TYPE_POINTER) {
                compile_error(
                        "error: operator '~' not supported on pointer operands\n");
            }
            TypeKind ot = promote_kind(node->children[0]->result_type);
            if (ot == TYPE_LONG) {
                fprintf(cg->output, "    not rax\n");
            } else {
                fprintf(cg->output, "    not eax\n");
            }
            node->result_type = ot;
        } else {
            /* unary + is a no-op; promoted type propagates */
            node->result_type = promote_kind(node->children[0]->result_type);
        }
        return;
    }
    if (node->type == AST_PREFIX_INC_DEC) {
        /* ++x or --x: update variable, result is new value.
         * Stage 41: pointers scale by sizeof(*p) and use 64-bit ops.
         * Stage 80: non-identifier lvalues use the general path. */
        if (node->children[0]->type != AST_VAR_REF) {
            codegen_inc_dec_general(cg, node);
            return;
        }
        const char *var_name = node->children[0]->value;
        LocalVar *lv = codegen_find_var(cg, var_name);
        if (lv) {
            if (lv->is_const) {
                compile_error(
                        "error: assignment to const variable '%s'\n", lv->name);
            }
            if (lv->is_static)
                emit_load_global(cg, "", lv->static_label, lv->size, lv->is_unsigned);
            else
                emit_load_local(cg, lv->offset, lv->size, lv->is_unsigned);
            if (lv->kind == TYPE_POINTER && lv->full_type) {
                int elem_size = type_size(lv->full_type->base);
                if (strcmp(node->value, "++") == 0) {
                    fprintf(cg->output, "    add rax, %d\n", elem_size);
                } else {
                    fprintf(cg->output, "    sub rax, %d\n", elem_size);
                }
                if (lv->is_static)
                    emit_store_global(cg, "", lv->static_label, lv->size, 1);
                else
                    emit_store_local(cg, lv->offset, lv->size, 1);
                node->result_type = TYPE_POINTER;
                node->full_type = lv->full_type;
            } else {
                int is_long = lv->size == 8;
                emit_int_step(cg, node->value, is_long);
                if (lv->is_static)
                    emit_store_global(cg, "", lv->static_label, lv->size, is_long);
                else
                    emit_store_local(cg, lv->offset, lv->size, is_long);
                node->result_type = is_long ? lv->kind : TYPE_INT;
            }
        } else {
            GlobalVar *gv = codegen_find_global(cg, var_name);
            if (!gv) {
                compile_error( "error: undeclared variable '%s'\n", var_name);
            }
            emit_load_global(cg, sp(cg), gv->name, gv->size, gv->is_unsigned);
            if (gv->kind == TYPE_POINTER && gv->full_type) {
                int elem_size = type_size(gv->full_type->base);
                if (strcmp(node->value, "++") == 0) {
                    fprintf(cg->output, "    add rax, %d\n", elem_size);
                } else {
                    fprintf(cg->output, "    sub rax, %d\n", elem_size);
                }
                emit_store_global(cg, sp(cg), gv->name, gv->size, 1);
                node->result_type = TYPE_POINTER;
                node->full_type = gv->full_type;
            } else {
                int is_long = gv->size == 8;
                emit_int_step(cg, node->value, is_long);
                emit_store_global(cg, sp(cg), gv->name, gv->size, is_long);
                node->result_type = is_long ? gv->kind : TYPE_INT;
            }
        }
        return;
    }
    if (node->type == AST_POSTFIX_INC_DEC) {
        /* x++ or x--: result is old value, then update variable.
         * Stage 41: pointers scale by sizeof(*p) and use 64-bit ops.
         * Stage 80: non-identifier lvalues use the general path. */
        if (node->children[0]->type != AST_VAR_REF) {
            codegen_inc_dec_general(cg, node);
            return;
        }
        const char *var_name = node->children[0]->value;
        LocalVar *lv = codegen_find_var(cg, var_name);
        if (lv) {
            if (lv->is_const) {
                compile_error(
                        "error: assignment to const variable '%s'\n", lv->name);
            }
            if (lv->is_static)
                emit_load_global(cg, "", lv->static_label, lv->size, lv->is_unsigned);
            else
                emit_load_local(cg, lv->offset, lv->size, lv->is_unsigned);
            if (lv->kind == TYPE_POINTER && lv->full_type) {
                int elem_size = type_size(lv->full_type->base);
                fprintf(cg->output, "    mov rcx, rax\n");  /* save old pointer */
                if (strcmp(node->value, "++") == 0) {
                    fprintf(cg->output, "    add rax, %d\n", elem_size);
                } else {
                    fprintf(cg->output, "    sub rax, %d\n", elem_size);
                }
                if (lv->is_static)
                    emit_store_global(cg, "", lv->static_label, lv->size, 1);
                else
                    emit_store_local(cg, lv->offset, lv->size, 1);
                fprintf(cg->output, "    mov rax, rcx\n");  /* result: old pointer */
                node->result_type = TYPE_POINTER;
                node->full_type = lv->full_type;
            } else {
                int is_long = lv->size == 8;
                fprintf(cg->output, is_long ? "    mov rcx, rax\n"
                                            : "    mov ecx, eax\n");  /* save old value */
                emit_int_step(cg, node->value, is_long);
                if (lv->is_static)
                    emit_store_global(cg, "", lv->static_label, lv->size, is_long);
                else
                    emit_store_local(cg, lv->offset, lv->size, is_long);
                fprintf(cg->output, is_long ? "    mov rax, rcx\n"
                                            : "    mov eax, ecx\n");  /* result: old value */
                node->result_type = is_long ? lv->kind : TYPE_INT;
            }
        } else {
            GlobalVar *gv = codegen_find_global(cg, var_name);
            if (!gv) {
                compile_error( "error: undeclared variable '%s'\n", var_name);
            }
            emit_load_global(cg, sp(cg), gv->name, gv->size, gv->is_unsigned);
            if (gv->kind == TYPE_POINTER && gv->full_type) {
                int elem_size = type_size(gv->full_type->base);
                fprintf(cg->output, "    mov rcx, rax\n");  /* save old pointer */
                if (strcmp(node->value, "++") == 0) {
                    fprintf(cg->output, "    add rax, %d\n", elem_size);
                } else {
                    fprintf(cg->output, "    sub rax, %d\n", elem_size);
                }
                emit_store_global(cg, sp(cg), gv->name, gv->size, 1);
                fprintf(cg->output, "    mov rax, rcx\n");  /* result: old pointer */
                node->result_type = TYPE_POINTER;
                node->full_type = gv->full_type;
            } else {
                int is_long = gv->size == 8;
                fprintf(cg->output, is_long ? "    mov rcx, rax\n"
                                            : "    mov ecx, eax\n");  /* save old value */
                emit_int_step(cg, node->value, is_long);
                emit_store_global(cg, sp(cg), gv->name, gv->size, is_long);
                fprintf(cg->output, is_long ? "    mov rax, rcx\n"
                                            : "    mov eax, ecx\n");  /* result: old value */
                node->result_type = is_long ? gv->kind : TYPE_INT;
            }
        }
        return;
    }
    if (node->type == AST_CAST) {
        /* Evaluate the source expression, then apply the widen/narrow
         * conversion used by assignment, arg-passing and return paths.
         * The cast's result type is its declared target type. */
        codegen_expression(cg, node->children[0]);
        TypeKind src = node->children[0]->result_type;
        TypeKind dst = node->decl_type;
        emit_convert(cg, src, dst);
        node->result_type = dst;
        return;
    }
    if (node->type == AST_FUNCTION_CALL) {
        int nargs = node->child_count;
        ASTNode *callee = codegen_find_function_decl(cg, node->value);

/* Emit type conversion for argument i against its declared parameter type. */
#define EMIT_ARG_CONVERT(call_node, callee_node, i) do { \
    if ((callee_node) && (i) < (callee_node)->child_count && \
        (callee_node)->children[(i)]->type == AST_PARAM) { \
        ASTNode *_p = (callee_node)->children[(i)]; \
        TypeKind _src = (call_node)->children[(i)]->result_type; \
        TypeKind _dst = _p->decl_type; \
        int _null_const = is_null_pointer_constant((call_node)->children[(i)]); \
        if (_dst == TYPE_POINTER || _src == TYPE_POINTER) { \
            if (_dst != TYPE_POINTER) { \
                compile_error( \
                        "error: function '%s' parameter '%s' expected integer argument, got pointer\n", \
                        (call_node)->value, _p->value); \
            } \
            if (_src != TYPE_POINTER && !_null_const) { \
                compile_error( \
                        "error: function '%s' parameter '%s' expected pointer argument, got integer\n", \
                        (call_node)->value, _p->value); \
            } \
            if (!_null_const && \
                    !pointer_types_assignable(_p->full_type, (call_node)->children[(i)]->full_type)) { \
                compile_error( \
                        "error: function '%s' parameter '%s' has incompatible pointer type\n", \
                        (call_node)->value, _p->value); \
            } \
        } else { \
            emit_convert(cg, _src, _dst); \
        } \
    } \
} while (0)

        /* Stage 91-01/112: does this call involve a struct/union or FP arg/return?
         * If so, take the general SysV marshalling path; otherwise keep the
         * existing scalar push/pop path byte-for-byte. */
        int involves_special = 0;
        if (callee) {
            if (is_struct_or_union_kind(callee->decl_type) ||
                    type_is_fp(callee->decl_type))
                involves_special = 1;
            int np_chk = count_params(callee);
            for (int i = 0; i < np_chk && i < nargs; i++) {
                if (is_struct_or_union_kind(callee->children[i]->decl_type) ||
                        type_is_fp(callee->children[i]->decl_type))
                    involves_special = 1;
            }
        }
        /* Also check actual argument types for undeclared callees and variadic extras. */
        if (!involves_special) {
            int i;
            for (i = 0; i < nargs; i++) {
                TypeKind akt = expr_result_type(cg, node->children[i]);
                if (type_is_fp(akt) || is_struct_or_union_kind(akt))
                    { involves_special = 1; break; }
            }
        }
        if (involves_special) {
            CallLayout L;
            /* Compute actual arg types so variadic extras classify correctly. */
            TypeKind actual_types[26];
            {
                int _i;
                for (_i = 0; _i < nargs; _i++)
                    actual_types[_i] = expr_result_type(cg, node->children[_i]);
            }
            compute_call_layout(&L, callee, nargs, node, actual_types, cg);

            /* Count XMM registers used (for variadic al register). */
            int xmm_arg_count = 0;
            {
                int ci;
                for (ci = 0; ci < nargs; ci++)
                    if (L.items[ci].xmm_idx >= 0) xmm_arg_count++;
            }

            /* Allocate a scratch slot for a struct return result (any class). */
            int ret_struct = callee && is_struct_or_union_kind(callee->decl_type);
            int ret_size   = ret_struct ? callee->full_type->size : 0;
            int ret_temp   = ret_struct ? claim_struct_ret_temp(cg, ret_size) : 0;

            /* Outgoing stack-argument area, padded so rsp is 16-byte aligned
             * at the call given the currently outstanding pushes. */
            int region = (L.stack_bytes + 7) & ~7;
            if (((cg->push_depth * 8 + region) % 16) != 0)
                region += 8;
            if (region > 0) {
                fprintf(cg->output, "    sub rsp, %d\n", region);
                cg->push_depth += region / 8;
            }

            /* Phase 1: evaluate memory-passed (stack) arguments into the area. */
            for (int i = 0; i < nargs; i++) {
                ArgSlot *s = &L.items[i];
                if (!s->mem) continue;
                if (s->is_struct) {
                    Type *st = emit_struct_addr(cg, node->children[i]);
                    int sz = st ? st->size : s->nbytes;
                    fprintf(cg->output, "    mov rsi, rax\n");
                    fprintf(cg->output, "    lea rdi, [rsp + %d]\n", s->stack_off);
                    emit_struct_copy(cg, sz);
                } else if (s->is_fp) {
                    /* FP stack arg (overflow beyond xmm7). */
                    codegen_expression(cg, node->children[i]);
                    EMIT_ARG_CONVERT(node, callee, i);
                    /* Stage 125/133: C99 §6.5.2.2p7 — float→double promotion in
                     * variadic and no-prototype calls. s->nbytes==8 because
                     * compute_call_layout defaults to 8 for extras (p==NULL). */
                    if (actual_types[i] == TYPE_FLOAT && callee &&
                        (callee->is_variadic || callee->is_no_prototype)) {
                        fprintf(cg->output, "    cvtss2sd xmm0, xmm0\n");
                        fprintf(cg->output, "    movsd [rsp + %d], xmm0\n", s->stack_off);
                    } else if (s->nbytes == 4) {
                        fprintf(cg->output, "    movss [rsp + %d], xmm0\n", s->stack_off);
                    } else {
                        fprintf(cg->output, "    movsd [rsp + %d], xmm0\n", s->stack_off);
                    }
                } else {
                    /* GP stack arg. */
                    codegen_expression(cg, node->children[i]);
                    EMIT_ARG_CONVERT(node, callee, i);
                    fprintf(cg->output, "    mov [rsp + %d], rax\n", s->stack_off);
                }
            }

            /* Phase 2: evaluate register-passed arguments, spilling each to the
             * temporary stack. The hidden sret pointer (if any) is first. */
            /* Spill descriptor: {is_xmm, reg_idx, is_float} */
            int spill_is_xmm[26];
            int spill_reg[26];
            int spill_is_float[26];
            int nspill = 0;
            if (L.sret) {
                fprintf(cg->output, "    lea rax, [rbp - %d]\n", ret_temp);
                fprintf(cg->output, "    push rax\n");
                cg->push_depth++;
                spill_is_xmm[nspill] = 0;
                spill_reg[nspill] = 0;
                spill_is_float[nspill] = 0;
                nspill++;
            }
            for (int i = 0; i < nargs; i++) {
                ArgSlot *s = &L.items[i];
                if (s->mem) continue;
                if (s->is_struct) {
                    emit_struct_addr(cg, node->children[i]);
                    fprintf(cg->output, "    mov r11, rax\n");
                    fprintf(cg->output, "    mov rax, [r11]\n");
                    fprintf(cg->output, "    push rax\n");
                    cg->push_depth++;
                    spill_is_xmm[nspill] = 0;
                    spill_reg[nspill] = s->gp_start;
                    spill_is_float[nspill] = 0;
                    nspill++;
                    if (s->gp_count == 2) {
                        fprintf(cg->output, "    mov rax, [r11 + 8]\n");
                        fprintf(cg->output, "    push rax\n");
                        cg->push_depth++;
                        spill_is_xmm[nspill] = 0;
                        spill_reg[nspill] = s->gp_start + 1;
                        spill_is_float[nspill] = 0;
                        nspill++;
                    }
                } else if (s->xmm_idx < 0) {
                    /* GP register arg. */
                    codegen_expression(cg, node->children[i]);
                    EMIT_ARG_CONVERT(node, callee, i);
                    fprintf(cg->output, "    push rax\n");
                    cg->push_depth++;
                    spill_is_xmm[nspill] = 0;
                    spill_reg[nspill] = s->gp_start;
                    spill_is_float[nspill] = 0;
                    nspill++;
                } else {
                    /* FP register arg: evaluate into xmm0, spill to stack. */
                    codegen_expression(cg, node->children[i]);
                    EMIT_ARG_CONVERT(node, callee, i);
                    /* Stage 125/133: C99 §6.5.2.2p7 — float→double promotion
                     * in variadic and no-prototype calls. s->nbytes==8 already. */
                    if (actual_types[i] == TYPE_FLOAT && callee &&
                        (callee->is_variadic || callee->is_no_prototype))
                        fprintf(cg->output, "    cvtss2sd xmm0, xmm0\n");
                    fprintf(cg->output, "    sub rsp, 8\n");
                    cg->push_depth++;
                    if (s->nbytes == 4)
                        fprintf(cg->output, "    movss [rsp], xmm0\n");
                    else
                        fprintf(cg->output, "    movsd [rsp], xmm0\n");
                    spill_is_xmm[nspill] = 1;
                    spill_reg[nspill] = s->xmm_idx;
                    spill_is_float[nspill] = (s->nbytes == 4) ? 1 : 0;
                    nspill++;
                }
            }
            /* Load the spilled values into their target registers. The j-th
             * spill (push order) sits at [rsp + (nspill-1-j)*8]. */
            for (int j = 0; j < nspill; j++) {
                int off = (nspill - 1 - j) * 8;
                if (spill_is_xmm[j]) {
                    if (spill_is_float[j])
                        fprintf(cg->output, "    movss xmm%d, [rsp + %d]\n",
                                spill_reg[j], off);
                    else
                        fprintf(cg->output, "    movsd xmm%d, [rsp + %d]\n",
                                spill_reg[j], off);
                } else {
                    fprintf(cg->output, "    mov %s, [rsp + %d]\n",
                            arg_regs[spill_reg[j]], off);
                }
            }
            if (nspill > 0) {
                fprintf(cg->output, "    add rsp, %d\n", nspill * 8);
                cg->push_depth -= nspill;
            }
            if (callee && callee->is_variadic)
                fprintf(cg->output, "    mov al, %d\n", xmm_arg_count);
            fprintf(cg->output, "    call %s%s\n", sp(cg), node->value);
            if (region > 0) {
                fprintf(cg->output, "    add rsp, %d\n", region);
                cg->push_depth -= region / 8;
            }

            /* Result handling. */
            if (ret_struct) {
                if (ret_size > 16) {
                    /* Memory class: result already in the sret buffer. */
                    fprintf(cg->output, "    lea rax, [rbp - %d]\n", ret_temp);
                } else {
                    /* Register class: spill rax:rdx into the temp, then point
                     * rax at it so consumers treat it as a struct lvalue. */
                    fprintf(cg->output, "    mov [rbp - %d], rax\n", ret_temp);
                    if (ret_size > 8)
                        fprintf(cg->output, "    mov [rbp - %d], rdx\n", ret_temp - 8);
                    fprintf(cg->output, "    lea rax, [rbp - %d]\n", ret_temp);
                }
                node->result_type = callee->decl_type;
                node->decl_type = callee->decl_type;
                node->full_type = callee->full_type;
            } else {
                node->result_type = node->decl_type;
                if (callee && callee->decl_type == TYPE_POINTER)
                    node->full_type = callee->full_type;
            }
            return;
        }

        if (nargs <= 6) {
            /* Evaluate all args left-to-right, push, then pop into regs. */
            for (int i = 0; i < nargs; i++) {
                codegen_expression(cg, node->children[i]);
                EMIT_ARG_CONVERT(node, callee, i);
                fprintf(cg->output, "    push rax\n");
                cg->push_depth++;
            }
            for (int i = nargs - 1; i >= 0; i--) {
                fprintf(cg->output, "    pop %s\n", arg_regs[i]);
                cg->push_depth--;
            }
            int needs_pad = (cg->push_depth % 2) != 0;
            if (needs_pad)
                fprintf(cg->output, "    sub rsp, 8\n");
            if (callee && callee->is_variadic)
                fprintf(cg->output, "    xor eax, eax\n");
            fprintf(cg->output, "    call %s%s\n", sp(cg), node->value);
            if (needs_pad)
                fprintf(cg->output, "    add rsp, 8\n");
        } else {
            /* Stage 68: N > 6 args — SysV AMD64 stack-passing protocol.
             * Alignment padding (if needed) goes deepest; then stack args
             * are pushed right-to-left (argN-1 first, arg6 last) so arg6
             * lands at the top of the stack and the callee finds it at
             * [rbp+16].  Register args are pushed after, then popped. */
            int num_stack = nargs - 6;
            int pad = ((cg->push_depth + num_stack) % 2) != 0 ? 1 : 0;
            int cleanup = (num_stack + pad) * 8;

            if (pad) {
                fprintf(cg->output, "    sub rsp, 8\n");
                cg->push_depth++;
            }
            /* Push stack args right-to-left. */
            for (int i = nargs - 1; i >= 6; i--) {
                codegen_expression(cg, node->children[i]);
                EMIT_ARG_CONVERT(node, callee, i);
                fprintf(cg->output, "    push rax\n");
                cg->push_depth++;
            }
            /* Push register args left-to-right. */
            for (int i = 0; i < 6; i++) {
                codegen_expression(cg, node->children[i]);
                EMIT_ARG_CONVERT(node, callee, i);
                fprintf(cg->output, "    push rax\n");
                cg->push_depth++;
            }
            /* Pop register args into rdi..r9. */
            for (int i = 5; i >= 0; i--) {
                fprintf(cg->output, "    pop %s\n", arg_regs[i]);
                cg->push_depth--;
            }
            if (callee && callee->is_variadic)
                fprintf(cg->output, "    xor eax, eax\n");
            fprintf(cg->output, "    call %s%s\n", sp(cg), node->value);
            fprintf(cg->output, "    add rsp, %d\n", cleanup);
            cg->push_depth -= (num_stack + pad);
        }
#undef EMIT_ARG_CONVERT

        node->result_type = node->decl_type;
        if (callee && callee->decl_type == TYPE_POINTER)
            node->full_type = callee->full_type;
        return;
    }
    if (node->type == AST_INDIRECT_CALL) {
        /* Stage 25-03: indirect call through a function pointer.
         * children[0] = callee expression (VAR_REF or DEREF of a fp);
         * children[1..n] = arguments. */
        int nargs = node->child_count - 1;
        /* Pre-validate VAR_REF callee: if the name is not a known variable
         * (local or global), it was not declared as a function pointer before
         * this call site — reject with the same message as a direct call to
         * an undeclared function. */
        if (node->children[0]->type == AST_VAR_REF) {
            const char *callee_name = node->children[0]->value;
            LocalVar *clv = codegen_find_var(cg, callee_name);
            GlobalVar *cgv = clv ? NULL : codegen_find_global(cg, callee_name);
            if (!clv && !cgv) {
                compile_error( "error: call to undefined function '%s'\n",
                        callee_name);
            }
        }
        /* Evaluate callee first so we can validate its type, then save
         * the function address before clobbering rax with arguments. */
        codegen_expression(cg, node->children[0]);
        if (node->children[0]->result_type != TYPE_POINTER ||
            !node->children[0]->full_type ||
            !node->children[0]->full_type->base ||
            node->children[0]->full_type->base->kind != TYPE_FUNCTION) {
            compile_error( "error: expression is not callable\n");
        }
        Type *fn = node->children[0]->full_type->base; /* TYPE_FUNCTION node */
        if (fn->param_count != nargs) {
            compile_error(
                    "error: indirect call expects %d arguments, got %d\n",
                    fn->param_count, nargs);
        }
        /* Save callee address below the arguments. */
        fprintf(cg->output, "    push rax\n");
        cg->push_depth++;

/* Emit type conversion for indirect-call argument i. */
#define EMIT_INDIRECT_ARG_CONVERT(fn_type, call_node, i) do { \
    TypeKind _src = (call_node)->children[(i) + 1]->result_type; \
    TypeKind _dst = (fn_type)->params[(i)]->kind; \
    if (_dst == TYPE_POINTER || _src == TYPE_POINTER) { \
        if (_dst != TYPE_POINTER) { \
            compile_error( \
                    "error: indirect call argument %d: expected integer, got pointer\n", \
                    (i) + 1); \
        } \
        if (_src != TYPE_POINTER) { \
            compile_error( \
                    "error: indirect call argument %d: expected pointer, got integer\n", \
                    (i) + 1); \
        } \
    } else { \
        emit_convert(cg, _src, _dst); \
    } \
} while (0)

        /* Detect whether any argument is FP; if so, use the layout-based path. */
        {
            int indirect_has_fp = 0;
            for (int _fi = 0; _fi < nargs; _fi++) {
                TypeKind _pt = (_fi < fn->param_count)
                               ? fn->params[_fi]->kind : TYPE_LONG;
                if (type_is_fp(_pt)) { indirect_has_fp = 1; break; }
            }
            if (indirect_has_fp) {
                /* Build a CallLayout from the function-pointer type. */
                CallLayout IL;
                IL.sret = 0;
                IL.count = nargs;
                int _gp_next = 0, _xmm_next = 0, _stk_off = 0;
                for (int i = 0; i < nargs; i++) {
                    ArgSlot *s = &IL.items[i];
                    s->gp_start = -1; s->gp_count = 0; s->xmm_idx = -1;
                    s->stack_off = -1; s->mem = 0; s->is_struct = 0;
                    TypeKind _pt = (i < fn->param_count)
                                   ? fn->params[i]->kind : TYPE_LONG;
                    s->is_fp = type_is_fp(_pt);
                    s->nbytes = type_kind_bytes(_pt);
                    if (s->is_fp) {
                        if (_xmm_next < 8) { s->xmm_idx = _xmm_next++; }
                        else { s->mem = 1; s->stack_off = _stk_off; _stk_off += 8; }
                    } else {
                        s->nbytes = 8;
                        if (_gp_next < 6) { s->gp_start = _gp_next++; s->gp_count = 1; }
                        else { s->mem = 1; s->stack_off = _stk_off; _stk_off += 8; }
                    }
                }
                IL.stack_bytes = _stk_off;

                /* Outgoing stack area — callee addr was already pushed so
                 * push_depth already accounts for it when computing alignment. */
                int region = (IL.stack_bytes + 7) & ~7;
                if (((cg->push_depth * 8 + region) % 16) != 0)
                    region += 8;
                if (region > 0) {
                    fprintf(cg->output, "    sub rsp, %d\n", region);
                    cg->push_depth += region / 8;
                }

                /* Phase 1: stack-passed args. */
                for (int i = 0; i < nargs; i++) {
                    ArgSlot *s = &IL.items[i];
                    if (!s->mem) continue;
                    codegen_expression(cg, node->children[i + 1]);
                    EMIT_INDIRECT_ARG_CONVERT(fn, node, i);
                    if (s->is_fp) {
                        if (s->nbytes == 4)
                            fprintf(cg->output, "    movss [rsp + %d], xmm0\n", s->stack_off);
                        else
                            fprintf(cg->output, "    movsd [rsp + %d], xmm0\n", s->stack_off);
                    } else {
                        fprintf(cg->output, "    mov [rsp + %d], rax\n", s->stack_off);
                    }
                }

                /* Phase 2: register-passed args — spill, then restore. */
                int sp_is_xmm[26];
                int sp_reg[26];
                int sp_is_float[26];
                int nsp = 0;
                for (int i = 0; i < nargs; i++) {
                    ArgSlot *s = &IL.items[i];
                    if (s->mem) continue;
                    codegen_expression(cg, node->children[i + 1]);
                    EMIT_INDIRECT_ARG_CONVERT(fn, node, i);
                    if (s->xmm_idx >= 0) {
                        fprintf(cg->output, "    sub rsp, 8\n");
                        cg->push_depth++;
                        if (s->nbytes == 4)
                            fprintf(cg->output, "    movss [rsp], xmm0\n");
                        else
                            fprintf(cg->output, "    movsd [rsp], xmm0\n");
                        sp_is_xmm[nsp] = 1;
                        sp_reg[nsp] = s->xmm_idx;
                        sp_is_float[nsp] = (s->nbytes == 4) ? 1 : 0;
                    } else {
                        fprintf(cg->output, "    push rax\n");
                        cg->push_depth++;
                        sp_is_xmm[nsp] = 0;
                        sp_reg[nsp] = s->gp_start;
                        sp_is_float[nsp] = 0;
                    }
                    nsp++;
                }
                for (int j = 0; j < nsp; j++) {
                    int off = (nsp - 1 - j) * 8;
                    if (sp_is_xmm[j]) {
                        if (sp_is_float[j])
                            fprintf(cg->output, "    movss xmm%d, [rsp + %d]\n",
                                    sp_reg[j], off);
                        else
                            fprintf(cg->output, "    movsd xmm%d, [rsp + %d]\n",
                                    sp_reg[j], off);
                    } else {
                        fprintf(cg->output, "    mov %s, [rsp + %d]\n",
                                arg_regs[sp_reg[j]], off);
                    }
                }
                if (nsp > 0) {
                    fprintf(cg->output, "    add rsp, %d\n", nsp * 8);
                    cg->push_depth -= nsp;
                }

                /* Callee address sits just above the stack arg area. */
                fprintf(cg->output, "    mov r10, [rsp + %d]\n", region);
                fprintf(cg->output, "    call r10\n");
                int total_cleanup = region + 8;
                if (total_cleanup > 0) {
                    fprintf(cg->output, "    add rsp, %d\n", total_cleanup);
                    cg->push_depth -= total_cleanup / 8;
                }
            } else if (nargs <= 6) {
                for (int i = 0; i < nargs; i++) {
                    codegen_expression(cg, node->children[i + 1]);
                    EMIT_INDIRECT_ARG_CONVERT(fn, node, i);
                    fprintf(cg->output, "    push rax\n");
                    cg->push_depth++;
                }
                for (int i = nargs - 1; i >= 0; i--) {
                    fprintf(cg->output, "    pop %s\n", arg_regs[i]);
                    cg->push_depth--;
                }
                fprintf(cg->output, "    pop r10\n");
                cg->push_depth--;
                int needs_pad = (cg->push_depth % 2) != 0;
                if (needs_pad) fprintf(cg->output, "    sub rsp, 8\n");
                fprintf(cg->output, "    call r10\n");
                if (needs_pad) fprintf(cg->output, "    add rsp, 8\n");
            } else {
                /* Stage 68: N > 6 indirect call, no FP args. */
                int num_stack = nargs - 6;
                int pad = ((cg->push_depth + num_stack) % 2) != 0 ? 1 : 0;
                if (pad) {
                    fprintf(cg->output, "    sub rsp, 8\n");
                    cg->push_depth++;
                }
                for (int i = nargs - 1; i >= 6; i--) {
                    codegen_expression(cg, node->children[i + 1]);
                    EMIT_INDIRECT_ARG_CONVERT(fn, node, i);
                    fprintf(cg->output, "    push rax\n");
                    cg->push_depth++;
                }
                for (int i = 0; i < 6; i++) {
                    codegen_expression(cg, node->children[i + 1]);
                    EMIT_INDIRECT_ARG_CONVERT(fn, node, i);
                    fprintf(cg->output, "    push rax\n");
                    cg->push_depth++;
                }
                for (int i = 5; i >= 0; i--) {
                    fprintf(cg->output, "    pop %s\n", arg_regs[i]);
                    cg->push_depth--;
                }
                int callee_slot = (num_stack + pad) * 8;
                fprintf(cg->output, "    mov r10, [rsp + %d]\n", callee_slot);
                fprintf(cg->output, "    call r10\n");
                int cleanup = (num_stack + pad + 1) * 8;
                fprintf(cg->output, "    add rsp, %d\n", cleanup);
                cg->push_depth -= (num_stack + pad + 1);
            }
        }
#undef EMIT_INDIRECT_ARG_CONVERT
        /* Result type from the function's declared return type. */
        Type *ret = fn->base;
        node->result_type = ret->kind;
        node->decl_type = ret->kind;
        if (ret->kind == TYPE_POINTER) {
            node->full_type = ret;
        }
        return;
    }
    if (node->type == AST_BINARY_OP) {
        const char *bop = node->value;
        /* Short-circuit logical operators — do not evaluate RHS unconditionally */
        if (strcmp(bop, "&&") == 0) {
            int label_id = cg->label_count++;
            codegen_expression(cg, node->children[0]);
            if (type_is_fp(node->children[0]->result_type)) {
                emit_fp_bool_to_rax(cg, node->children[0]->result_type);
                fprintf(cg->output, "    test rax, rax\n");
            } else if (node->children[0]->result_type == TYPE_LONG) {
                fprintf(cg->output, "    cmp rax, 0\n");
            } else {
                fprintf(cg->output, "    cmp eax, 0\n");
            }
            fprintf(cg->output, "    je .L_and_false_%d\n", label_id);
            codegen_expression(cg, node->children[1]);
            if (type_is_fp(node->children[1]->result_type)) {
                emit_fp_bool_to_rax(cg, node->children[1]->result_type);
                fprintf(cg->output, "    test rax, rax\n");
            } else if (node->children[1]->result_type == TYPE_LONG) {
                fprintf(cg->output, "    cmp rax, 0\n");
            } else {
                fprintf(cg->output, "    cmp eax, 0\n");
            }
            fprintf(cg->output, "    setne al\n");
            fprintf(cg->output, "    movzx eax, al\n");
            fprintf(cg->output, "    jmp .L_and_end_%d\n", label_id);
            fprintf(cg->output, ".L_and_false_%d:\n", label_id);
            fprintf(cg->output, "    mov eax, 0\n");
            fprintf(cg->output, ".L_and_end_%d:\n", label_id);
            node->result_type = TYPE_INT;
            return;
        }
        if (strcmp(bop, "||") == 0) {
            int label_id = cg->label_count++;
            codegen_expression(cg, node->children[0]);
            if (type_is_fp(node->children[0]->result_type)) {
                emit_fp_bool_to_rax(cg, node->children[0]->result_type);
                fprintf(cg->output, "    test rax, rax\n");
            } else if (node->children[0]->result_type == TYPE_LONG) {
                fprintf(cg->output, "    cmp rax, 0\n");
            } else {
                fprintf(cg->output, "    cmp eax, 0\n");
            }
            fprintf(cg->output, "    jne .L_or_true_%d\n", label_id);
            codegen_expression(cg, node->children[1]);
            if (type_is_fp(node->children[1]->result_type)) {
                emit_fp_bool_to_rax(cg, node->children[1]->result_type);
                fprintf(cg->output, "    test rax, rax\n");
            } else if (node->children[1]->result_type == TYPE_LONG) {
                fprintf(cg->output, "    cmp rax, 0\n");
            } else {
                fprintf(cg->output, "    cmp eax, 0\n");
            }
            fprintf(cg->output, "    setne al\n");
            fprintf(cg->output, "    movzx eax, al\n");
            fprintf(cg->output, "    jmp .L_or_end_%d\n", label_id);
            fprintf(cg->output, ".L_or_true_%d:\n", label_id);
            fprintf(cg->output, "    mov eax, 1\n");
            fprintf(cg->output, ".L_or_end_%d:\n", label_id);
            node->result_type = TYPE_INT;
            return;
        }
        /* Stage 16-03: shift operators `<<` and `>>` are integer-only
         * and the result type follows the promoted type of the LEFT
         * operand alone. The right operand is evaluated, integer-
         * promoted, and only its low byte (cl) is consumed as the
         * shift count. Pointer or array operands on either side are
         * rejected with the existing diagnostic shape. */
        /* Stage 16-04: bitwise binary operators `&` / `^` / `|` are
         * integer-only. Operands undergo the usual integer promotion
         * (char/short → int; long stays long; mixed → long). The
         * result type follows the common arithmetic type. Pointer or
         * array operands on either side are rejected with the
         * existing diagnostic shape. */
        if (strcmp(node->value, "&") == 0 || strcmp(node->value, "^") == 0 ||
            strcmp(node->value, "|") == 0) {
            const char *bw = node->value;
            TypeKind lt = expr_result_type(cg, node->children[0]);
            TypeKind rt = expr_result_type(cg, node->children[1]);
            if (lt == TYPE_POINTER || rt == TYPE_POINTER) {
                compile_error(
                        "error: operator '%s' not supported on pointer operands\n",
                        bw);
            }
            TypeKind common = common_arith_kind(lt, rt);
            codegen_expression(cg, node->children[0]);
            if (common == TYPE_LONG &&
                node->children[0]->result_type != TYPE_LONG) {
                fprintf(cg->output, "    movsxd rax, eax\n");
            }
            fprintf(cg->output, "    push rax\n");
            cg->push_depth++;
            codegen_expression(cg, node->children[1]);
            if (common == TYPE_LONG &&
                node->children[1]->result_type != TYPE_LONG) {
                fprintf(cg->output, "    movsxd rax, eax\n");
            }
            fprintf(cg->output, "    pop rcx\n");
            cg->push_depth--;
            const char *insn = (strcmp(bw, "&") == 0) ? "and"
                             : (strcmp(bw, "^") == 0) ? "xor" : "or";
            if (common == TYPE_LONG) {
                fprintf(cg->output, "    %s rax, rcx\n", insn);
            } else {
                fprintf(cg->output, "    %s eax, ecx\n", insn);
            }
            node->result_type = common;
            /* Stage 40: propagate unsigned result from UAC. */
            node->is_unsigned = uac_is_unsigned(
                node->children[0]->result_type, node->children[0]->is_unsigned,
                node->children[1]->result_type, node->children[1]->is_unsigned);
            return;
        }
        if (strcmp(node->value, "<<") == 0 || strcmp(node->value, ">>") == 0) {
            const char *sop = node->value;
            TypeKind lt = expr_result_type(cg, node->children[0]);
            TypeKind rt = expr_result_type(cg, node->children[1]);
            if (lt == TYPE_POINTER || rt == TYPE_POINTER) {
                compile_error(
                        "error: operator '%s' not supported on pointer operands\n",
                        sop);
            }
            codegen_expression(cg, node->children[0]);
            fprintf(cg->output, "    push rax\n");
            cg->push_depth++;
            codegen_expression(cg, node->children[1]);
            fprintf(cg->output, "    pop rcx\n");
            cg->push_depth--;
            /* After the pop, rcx = left, rax = right (count). Swap so
             * left is in rax and the count's low byte is addressable
             * as cl. */
            fprintf(cg->output, "    xchg rax, rcx\n");
            TypeKind result = promote_kind(node->children[0]->result_type);
            /* Stage 40: unsigned right shift uses shr; signed uses sar. */
            const char *insn;
            if (strcmp(sop, "<<") == 0) {
                insn = "shl";
            } else if (node->children[0]->is_unsigned) {
                insn = "shr";
            } else {
                insn = "sar";
            }
            if (result == TYPE_LONG) {
                fprintf(cg->output, "    %s rax, cl\n", insn);
            } else {
                fprintf(cg->output, "    %s eax, cl\n", insn);
            }
            node->result_type = result;
            node->is_unsigned = node->children[0]->is_unsigned;
            return;
        }
        /* Stage 110: FP arithmetic (addss/addsd/subss/subsd/mulss/mulsd/divss/divsd).
         * Handled before the integer path.  Convention after save/restore:
         *   xmm0 = right operand, xmm1 = left operand.
         * Non-commutative ops (sub, div) use  xmm1 op= xmm0,  result → xmm0. */
        {
            TypeKind fp_lt = expr_result_type(cg, node->children[0]);
            TypeKind fp_rt = expr_result_type(cg, node->children[1]);
            int fp_is_arith = (strcmp(node->value, "+") == 0 ||
                               strcmp(node->value, "-") == 0 ||
                               strcmp(node->value, "*") == 0 ||
                               strcmp(node->value, "/") == 0);
            if (fp_is_arith && (type_is_fp(fp_lt) || type_is_fp(fp_rt))) {
                const char *bop = node->value;
                TypeKind result = fp_common_arith_kind(fp_lt, fp_rt);
                int use_double = (result == TYPE_DOUBLE);

                /* Evaluate left operand into xmm0, then save to stack. */
                codegen_expression(cg, node->children[0]);
                /* Convert left if needed (int→FP or float→double). */
                if (!type_is_fp(node->children[0]->result_type)) {
                    if (use_double)
                        fprintf(cg->output, "    cvtsi2sd xmm0, rax\n");
                    else
                        fprintf(cg->output, "    cvtsi2ss xmm0, rax\n");
                } else if (node->children[0]->result_type == TYPE_FLOAT && use_double) {
                    fprintf(cg->output, "    cvtss2sd xmm0, xmm0\n");
                }
                /* Save left operand: SSE2 has no push xmm0 — use stack slot. */
                fprintf(cg->output, "    sub rsp, 8\n");
                if (use_double)
                    fprintf(cg->output, "    movsd [rsp], xmm0\n");
                else
                    fprintf(cg->output, "    movss [rsp], xmm0\n");
                cg->push_depth++;

                /* Evaluate right operand into xmm0. */
                codegen_expression(cg, node->children[1]);
                if (!type_is_fp(node->children[1]->result_type)) {
                    if (use_double)
                        fprintf(cg->output, "    cvtsi2sd xmm0, rax\n");
                    else
                        fprintf(cg->output, "    cvtsi2ss xmm0, rax\n");
                } else if (node->children[1]->result_type == TYPE_FLOAT && use_double) {
                    fprintf(cg->output, "    cvtss2sd xmm0, xmm0\n");
                }

                /* Restore left into xmm1; pop stack.
                 * After this: xmm0 = right, xmm1 = left. */
                if (use_double)
                    fprintf(cg->output, "    movsd xmm1, [rsp]\n");
                else
                    fprintf(cg->output, "    movss xmm1, [rsp]\n");
                fprintf(cg->output, "    add rsp, 8\n");
                cg->push_depth--;

                /* Emit arithmetic instruction.
                 * Commutative (+, *): result in xmm0 directly.
                 * Non-commutative (-, /): compute xmm1 op xmm0, move to xmm0. */
                if (strcmp(bop, "+") == 0) {
                    fprintf(cg->output, use_double
                        ? "    addsd xmm0, xmm1\n"
                        : "    addss xmm0, xmm1\n");
                } else if (strcmp(bop, "-") == 0) {
                    fprintf(cg->output, use_double
                        ? "    subsd xmm1, xmm0\n"
                        : "    subss xmm1, xmm0\n");
                    fprintf(cg->output, use_double
                        ? "    movsd xmm0, xmm1\n"
                        : "    movss xmm0, xmm1\n");
                } else if (strcmp(bop, "*") == 0) {
                    fprintf(cg->output, use_double
                        ? "    mulsd xmm0, xmm1\n"
                        : "    mulss xmm0, xmm1\n");
                } else { /* "/" */
                    fprintf(cg->output, use_double
                        ? "    divsd xmm1, xmm0\n"
                        : "    divss xmm1, xmm0\n");
                    fprintf(cg->output, use_double
                        ? "    movsd xmm0, xmm1\n"
                        : "    movss xmm0, xmm1\n");
                }
                node->result_type = result;
                return;
            }
        }
        /* Stage 111: FP comparison block (==, !=, <, <=, >, >=) when either
         * operand is float or double.  Uses ucomiss/ucomisd with save/restore
         * convention; result is 0/1 in rax (TYPE_INT). */
        {
            TypeKind fp_lt = expr_result_type(cg, node->children[0]);
            TypeKind fp_rt = expr_result_type(cg, node->children[1]);
            int fp_is_cmp = (strcmp(node->value, "==") == 0 ||
                             strcmp(node->value, "!=") == 0 ||
                             strcmp(node->value, "<")  == 0 ||
                             strcmp(node->value, "<=") == 0 ||
                             strcmp(node->value, ">")  == 0 ||
                             strcmp(node->value, ">=") == 0);
            if (fp_is_cmp && (type_is_fp(fp_lt) || type_is_fp(fp_rt))) {
                const char *bop = node->value;
                TypeKind result = fp_common_arith_kind(fp_lt, fp_rt);
                int use_double = (result == TYPE_DOUBLE);

                /* Evaluate left operand into xmm0, convert to common FP type. */
                codegen_expression(cg, node->children[0]);
                if (!type_is_fp(node->children[0]->result_type)) {
                    if (use_double)
                        fprintf(cg->output, "    cvtsi2sd xmm0, rax\n");
                    else
                        fprintf(cg->output, "    cvtsi2ss xmm0, rax\n");
                } else if (node->children[0]->result_type == TYPE_FLOAT && use_double) {
                    fprintf(cg->output, "    cvtss2sd xmm0, xmm0\n");
                }
                /* Save left to stack (SSE2 has no push xmm0). */
                fprintf(cg->output, "    sub rsp, 8\n");
                if (use_double)
                    fprintf(cg->output, "    movsd [rsp], xmm0\n");
                else
                    fprintf(cg->output, "    movss [rsp], xmm0\n");
                cg->push_depth++;

                /* Evaluate right operand into xmm0, convert to common FP type. */
                codegen_expression(cg, node->children[1]);
                if (!type_is_fp(node->children[1]->result_type)) {
                    if (use_double)
                        fprintf(cg->output, "    cvtsi2sd xmm0, rax\n");
                    else
                        fprintf(cg->output, "    cvtsi2ss xmm0, rax\n");
                } else if (node->children[1]->result_type == TYPE_FLOAT && use_double) {
                    fprintf(cg->output, "    cvtss2sd xmm0, xmm0\n");
                }

                /* Restore left into xmm1; pop stack.
                 * After this: xmm0 = right, xmm1 = left. */
                if (use_double)
                    fprintf(cg->output, "    movsd xmm1, [rsp]\n");
                else
                    fprintf(cg->output, "    movss xmm1, [rsp]\n");
                fprintf(cg->output, "    add rsp, 8\n");
                cg->push_depth--;

                /* ucomiss/ucomisd xmm1, xmm0: compares left (xmm1) vs right (xmm0). */
                fprintf(cg->output, use_double
                    ? "    ucomisd xmm1, xmm0\n"
                    : "    ucomiss xmm1, xmm0\n");

                if (strcmp(bop, "<") == 0) {
                    fprintf(cg->output, "    setb al\n");
                } else if (strcmp(bop, "<=") == 0) {
                    fprintf(cg->output, "    setbe al\n");
                } else if (strcmp(bop, ">") == 0) {
                    fprintf(cg->output, "    seta al\n");
                } else if (strcmp(bop, ">=") == 0) {
                    fprintf(cg->output, "    setae al\n");
                } else if (strcmp(bop, "==") == 0) {
                    /* equal AND not NaN (NaN == NaN must be false per C99) */
                    fprintf(cg->output, "    sete al\n");
                    fprintf(cg->output, "    setnp cl\n");
                    fprintf(cg->output, "    and al, cl\n");
                } else { /* != */
                    /* not-equal OR NaN (NaN != NaN must be true per C99) */
                    fprintf(cg->output, "    setne al\n");
                    fprintf(cg->output, "    setp cl\n");
                    fprintf(cg->output, "    or al, cl\n");
                }
                fprintf(cg->output, "    movzx rax, al\n");
                node->result_type = TYPE_INT;
                return;
            }
        }
        const char *op = node->value;
        int is_arith = (strcmp(op, "+") == 0 || strcmp(op, "-") == 0 ||
                        strcmp(op, "*") == 0 || strcmp(op, "/") == 0 ||
                        strcmp(op, "%") == 0);
        int is_cmp = (strcmp(op, "==") == 0 || strcmp(op, "!=") == 0 ||
                      strcmp(op, "<")  == 0 || strcmp(op, "<=") == 0 ||
                      strcmp(op, ">")  == 0 || strcmp(op, ">=") == 0);
        /* For arithmetic and comparison operators, select a common type
         * after promotion. If the common type is long, both operands must
         * live in the full rax before the op — sign-extend int-sized
         * sides with movsxd. */
        TypeKind common = TYPE_INT;
        /* Stage 12-06: a pointer operand on either side of `==` or
         * `!=` makes this a pointer comparison: use the 64-bit cmp
         * path and skip the integer movsxd widening on pointer
         * operands (they are already in the full rax).
         *
         * Stage 13-04: `T* + int`, `int + T*`, and `T* - int` are
         * pointer arithmetic — the integer side is scaled by
         * sizeof(*p) before the add/sub. `T* + T*`, `int - T*`,
         * and other operators with a pointer operand are rejected.
         */
        int is_pointer_cmp = 0;
        int is_pointer_arith = 0;
        int is_pointer_diff = 0;
        if (is_arith || is_cmp) {
            TypeKind lt = expr_result_type(cg, node->children[0]);
            TypeKind rt = expr_result_type(cg, node->children[1]);
            if (lt == TYPE_POINTER || rt == TYPE_POINTER) {
                if (strcmp(op, "==") == 0 || strcmp(op, "!=") == 0 ||
                    strcmp(op, "<")  == 0 || strcmp(op, "<=") == 0 ||
                    strcmp(op, ">")  == 0 || strcmp(op, ">=") == 0) {
                    is_pointer_cmp = 1;
                    common = TYPE_LONG;
                } else if (strcmp(op, "+") == 0) {
                    if (lt == TYPE_POINTER && rt == TYPE_POINTER) {
                        compile_error(
                                "error: cannot add two pointers\n");
                    }
                    is_pointer_arith = 1;
                    common = TYPE_LONG;
                } else if (strcmp(op, "-") == 0) {
                    if (lt == TYPE_POINTER && rt == TYPE_POINTER) {
                        /* Stage 41: pointer difference p1 - p2. */
                        is_pointer_diff = 1;
                        common = TYPE_LONG;
                    } else {
                        if (rt == TYPE_POINTER) {
                            compile_error(
                                    "error: cannot subtract pointer from integer\n");
                        }
                        is_pointer_arith = 1;
                        common = TYPE_LONG;
                    }
                } else {
                    compile_error(
                            "error: operator '%s' not supported on pointer operands\n",
                            op);
                }
            } else {
                common = common_arith_kind(lt, rt);
            }
        }

        /* Evaluate left into rax/eax */
        codegen_expression(cg, node->children[0]);
        if ((is_arith || is_cmp) && common == TYPE_LONG &&
            node->children[0]->result_type != TYPE_LONG &&
            node->children[0]->result_type != TYPE_POINTER &&
            !node->children[0]->is_unsigned) {
            /* Stage 40: unsigned 32-bit is already zero-extended; skip movsxd. */
            fprintf(cg->output, "    movsxd rax, eax\n");
        }
        fprintf(cg->output, "    push rax\n");
        cg->push_depth++;
        /* Evaluate right into rax/eax */
        codegen_expression(cg, node->children[1]);
        if ((is_arith || is_cmp) && common == TYPE_LONG &&
            node->children[1]->result_type != TYPE_LONG &&
            node->children[1]->result_type != TYPE_POINTER &&
            !node->children[1]->is_unsigned) {
            fprintf(cg->output, "    movsxd rax, eax\n");
        }
        /* Pop left into rcx; now rcx=left, rax=right */
        fprintf(cg->output, "    pop rcx\n");
        cg->push_depth--;

        /* Stage 12-06: validate pointer comparison operand combinations
         * after both sides are evaluated (so result_type / full_type
         * are populated). Two pointers: chains must match. Pointer +
         * integer: the integer side must be the null pointer constant
         * `0`; any non-zero integer is rejected. */
        if (is_pointer_cmp) {
            ASTNode *lhs = node->children[0];
            ASTNode *rhs = node->children[1];
            int lhs_ptr = (lhs->result_type == TYPE_POINTER);
            int rhs_ptr = (rhs->result_type == TYPE_POINTER);
            int is_relcmp = (strcmp(op, "<")  == 0 || strcmp(op, "<=") == 0 ||
                             strcmp(op, ">")  == 0 || strcmp(op, ">=") == 0);
            if (lhs_ptr && rhs_ptr) {
                /* Stage 161: void * is comparable with any object pointer per
                 * C99 §6.5.9; use pointer_types_assignable (which allows
                 * void* on either side) instead of pointer_types_equal. */
                if (!pointer_types_assignable(lhs->full_type, rhs->full_type)) {
                    compile_error(
                            "error: incompatible pointer types in comparison\n");
                }
            } else if (is_relcmp) {
                compile_error(
                        "error: relational comparison requires two pointer operands\n");
            } else if (lhs_ptr && !rhs_ptr) {
                /* Stage 132: accept any integer constant (null or non-null)
                 * for == and !=; non-constant integers remain an error. */
                if (!is_integer_constant(rhs)) {
                    compile_error(
                            "error: comparing pointer with non-constant integer\n");
                }
            } else if (!lhs_ptr && rhs_ptr) {
                if (!is_integer_constant(lhs)) {
                    compile_error(
                            "error: comparing pointer with non-constant integer\n");
                }
            }
        }

        /* Stage 13-04: pointer arithmetic. By the time we get here both
         * sides are evaluated; rcx = LHS, rax = RHS. The existing
         * widening at LHS/RHS evaluation has already promoted the
         * integer side to 64 bits (common == TYPE_LONG). The pointer
         * side is in full rax/rcx unchanged. Scale the integer side
         * by sizeof(*p), then add/subtract. The pointer side has
         * already populated full_type via codegen_expression. */
        if (is_pointer_arith) {
            int lhs_is_ptr = (node->children[0]->result_type == TYPE_POINTER);
            Type *ptr_type = lhs_is_ptr ? node->children[0]->full_type
                                        : node->children[1]->full_type;
            if (!ptr_type || ptr_type->kind != TYPE_POINTER) {
                compile_error(
                        "error: pointer arithmetic missing pointer type\n");
            }
            /* Stage 38: pointer arithmetic on void * is not allowed. */
            if (ptr_type->base && ptr_type->base->kind == TYPE_VOID) {
                compile_error(
                        "error: cannot perform pointer arithmetic on void pointer\n");
            }
            /* Stage 41: pointer arithmetic on function pointers is not allowed. */
            if (ptr_type->base && ptr_type->base->kind == TYPE_FUNCTION) {
                compile_error(
                        "error: cannot perform pointer arithmetic on function pointer\n");
            }
            int elem_size = type_size(ptr_type->base);
            if (lhs_is_ptr) {
                /* Pointer in rcx, integer in rax. */
                if (elem_size != 1) {
                    fprintf(cg->output, "    imul rax, rax, %d\n", elem_size);
                }
                if (strcmp(op, "+") == 0) {
                    fprintf(cg->output, "    add rax, rcx\n");
                } else { /* "-" */
                    fprintf(cg->output, "    sub rcx, rax\n");
                    fprintf(cg->output, "    mov rax, rcx\n");
                }
            } else {
                /* Integer in rcx, pointer in rax. Op is "+" — `int - ptr`
                 * was rejected in the type-check phase above. */
                if (elem_size != 1) {
                    fprintf(cg->output, "    imul rcx, rcx, %d\n", elem_size);
                }
                fprintf(cg->output, "    add rax, rcx\n");
            }
            node->result_type = TYPE_POINTER;
            node->full_type = ptr_type;
            return;
        }

        /* Stage 41: pointer difference p1 - p2. Both sides evaluated;
         * rcx = p1 (LHS), rax = p2 (RHS). Validate matching pointee
         * types, subtract addresses (byte delta), divide by sizeof(*p1)
         * to produce a signed element-count (ptrdiff_t-equivalent long). */
        if (is_pointer_diff) {
            Type *lptr = node->children[0]->full_type;
            Type *rptr = node->children[1]->full_type;
            if (!lptr || lptr->kind != TYPE_POINTER ||
                !rptr || rptr->kind != TYPE_POINTER) {
                compile_error(
                        "error: pointer subtraction missing pointer type\n");
            }
            if ((lptr->base && lptr->base->kind == TYPE_VOID) ||
                (rptr->base && rptr->base->kind == TYPE_VOID)) {
                compile_error(
                        "error: cannot perform pointer arithmetic on void pointer\n");
            }
            if ((lptr->base && lptr->base->kind == TYPE_FUNCTION) ||
                (rptr->base && rptr->base->kind == TYPE_FUNCTION)) {
                compile_error(
                        "error: cannot perform pointer arithmetic on function pointer\n");
            }
            if (!pointer_types_equal(lptr, rptr)) {
                compile_error(
                        "error: incompatible pointer types in subtraction\n");
            }
            int elem_size = type_size(lptr->base);
            /* rcx = p1, rax = p2; compute p1 - p2 in bytes then divide. */
            fprintf(cg->output, "    sub rcx, rax\n");
            fprintf(cg->output, "    mov rax, rcx\n");
            if (elem_size > 1) {
                fprintf(cg->output, "    cqo\n");
                fprintf(cg->output, "    mov rcx, %d\n", elem_size);
                fprintf(cg->output, "    idiv rcx\n");
            }
            node->result_type = TYPE_LONG;
            return;
        }

        /* Stage 40: compute result signedness via UAC now that both children
         * have been evaluated and their is_unsigned flags are set. */
        int op_is_unsigned = 0;
        if (!is_pointer_cmp && !is_pointer_arith && !is_pointer_diff && (is_arith || is_cmp)) {
            op_is_unsigned = uac_is_unsigned(
                node->children[0]->result_type, node->children[0]->is_unsigned,
                node->children[1]->result_type, node->children[1]->is_unsigned);
        }

        if (is_arith && common == TYPE_LONG) {
            if (strcmp(op, "+") == 0) {
                fprintf(cg->output, "    add rax, rcx\n");
            } else if (strcmp(op, "-") == 0) {
                /* left - right: rcx - rax */
                fprintf(cg->output, "    sub rcx, rax\n");
                fprintf(cg->output, "    mov rax, rcx\n");
            } else if (strcmp(op, "*") == 0) {
                fprintf(cg->output, "    imul rax, rcx\n");
            } else if (strcmp(op, "/") == 0) {
                /* left / right: rcx / rax */
                fprintf(cg->output, "    xchg rax, rcx\n");
                if (op_is_unsigned) {
                    fprintf(cg->output, "    xor edx, edx\n");
                    fprintf(cg->output, "    div rcx\n");
                } else {
                    fprintf(cg->output, "    cqo\n");
                    fprintf(cg->output, "    idiv rcx\n");
                }
            } else { /* "%" */
                /* left % right: remainder of rcx / rax. */
                fprintf(cg->output, "    xchg rax, rcx\n");
                if (op_is_unsigned) {
                    fprintf(cg->output, "    xor edx, edx\n");
                    fprintf(cg->output, "    div rcx\n");
                } else {
                    fprintf(cg->output, "    cqo\n");
                    fprintf(cg->output, "    idiv rcx\n");
                }
                fprintf(cg->output, "    mov rax, rdx\n");
            }
            node->result_type = TYPE_LONG;
            node->is_unsigned = op_is_unsigned;
            return;
        }
        if (strcmp(op, "+") == 0) {
            fprintf(cg->output, "    add eax, ecx\n");
            node->result_type = TYPE_INT;
            node->is_unsigned = op_is_unsigned;
        } else if (strcmp(op, "-") == 0) {
            /* left - right: ecx - eax */
            fprintf(cg->output, "    sub ecx, eax\n");
            fprintf(cg->output, "    mov eax, ecx\n");
            node->result_type = TYPE_INT;
            node->is_unsigned = op_is_unsigned;
        } else if (strcmp(op, "*") == 0) {
            fprintf(cg->output, "    imul eax, ecx\n");
            node->result_type = TYPE_INT;
            node->is_unsigned = op_is_unsigned;
        } else if (strcmp(op, "/") == 0) {
            /* left / right: ecx / eax */
            fprintf(cg->output, "    xchg eax, ecx\n");
            if (op_is_unsigned) {
                fprintf(cg->output, "    xor edx, edx\n");
                fprintf(cg->output, "    div ecx\n");
            } else {
                fprintf(cg->output, "    cdq\n");
                fprintf(cg->output, "    idiv ecx\n");
            }
            node->result_type = TYPE_INT;
            node->is_unsigned = op_is_unsigned;
        } else if (strcmp(op, "%") == 0) {
            /* left % right: remainder of ecx / eax. */
            fprintf(cg->output, "    xchg eax, ecx\n");
            if (op_is_unsigned) {
                fprintf(cg->output, "    xor edx, edx\n");
                fprintf(cg->output, "    div ecx\n");
            } else {
                fprintf(cg->output, "    cdq\n");
                fprintf(cg->output, "    idiv ecx\n");
            }
            fprintf(cg->output, "    mov eax, edx\n");
            node->result_type = TYPE_INT;
            node->is_unsigned = op_is_unsigned;
        } else {
            /* Comparisons: compare left (rcx/ecx) with right (rax/eax),
             * using the width of the common type after promotion. Result
             * is a normalized 0/1 in eax of type int.
             * Stage 40: use unsigned setcc variants when op_is_unsigned. */
            const char *setcc = NULL;
            if      (strcmp(op, "==") == 0) setcc = "sete";
            else if (strcmp(op, "!=") == 0) setcc = "setne";
            else if (op_is_unsigned || is_pointer_cmp) {
                if      (strcmp(op, "<")  == 0) setcc = "setb";
                else if (strcmp(op, "<=") == 0) setcc = "setbe";
                else if (strcmp(op, ">")  == 0) setcc = "seta";
                else if (strcmp(op, ">=") == 0) setcc = "setae";
            } else {
                if      (strcmp(op, "<")  == 0) setcc = "setl";
                else if (strcmp(op, "<=") == 0) setcc = "setle";
                else if (strcmp(op, ">")  == 0) setcc = "setg";
                else if (strcmp(op, ">=") == 0) setcc = "setge";
            }
            if (common == TYPE_LONG) {
                fprintf(cg->output, "    cmp rcx, rax\n");
            } else {
                fprintf(cg->output, "    cmp ecx, eax\n");
            }
            fprintf(cg->output, "    %s al\n", setcc);
            fprintf(cg->output, "    movzx eax, al\n");
            node->result_type = TYPE_INT;
        }
        return;
    }
    if (node->type == AST_CONDITIONAL_EXPR) {
        int label_id = cg->label_count++;
        ASTNode *cond_node  = node->children[0];
        ASTNode *true_node  = node->children[1];
        ASTNode *false_node = node->children[2];

        /* Stage 114: pre-compute the common result type so we can normalize
         * each branch at code-gen time (before the jmp / end label).
         * When one branch is FP and the other is int, emit_fp_widen_if_needed
         * converts the int result in rax to xmm0 so both paths leave the
         * value in the same register. */
        TypeKind pre_tk = sizeof_type_of_expr(cg, true_node);
        TypeKind pre_fk = sizeof_type_of_expr(cg, false_node);
        TypeKind common_fp = TYPE_INT; /* TYPE_INT means "not FP" here */
        if (type_is_fp(pre_tk) || type_is_fp(pre_fk))
            common_fp = fp_common_arith_kind(pre_tk, pre_fk);
        /* Defect 2B: when the common integer type is 64-bit, a signed 32-bit
         * branch is sign-extended before the join.  An unsigned 32-bit branch
         * is already zero-extended (32-bit writes clear the upper half). */
        int common_is_64 = 0;
        if (!type_is_fp(common_fp) &&
            pre_tk != TYPE_POINTER && pre_fk != TYPE_POINTER) {
            TypeKind ck = common_arith_kind(promote_kind(pre_tk),
                                            promote_kind(pre_fk));
            common_is_64 = (ck == TYPE_LONG || ck == TYPE_LONG_LONG ||
                            ck == TYPE_UNSIGNED_LONG_LONG);
        }

        codegen_expression(cg, cond_node);
        if (type_is_fp(cond_node->result_type)) {
            emit_fp_bool_to_rax(cg, cond_node->result_type);
            fprintf(cg->output, "    cmp eax, 0\n");
        } else if (cond_node->result_type == TYPE_LONG ||
                   cond_node->result_type == TYPE_POINTER) {
            fprintf(cg->output, "    cmp rax, 0\n");
        } else {
            fprintf(cg->output, "    cmp eax, 0\n");
        }
        fprintf(cg->output, "    je .L_cond_false_%d\n", label_id);

        codegen_expression(cg, true_node);
        if (type_is_fp(common_fp))
            emit_fp_widen_if_needed(cg, true_node->result_type, common_fp);
        else if (common_is_64 && promote_kind(true_node->result_type) == TYPE_INT &&
                 !true_node->is_unsigned)
            fprintf(cg->output, "    movsxd rax, eax\n");
        fprintf(cg->output, "    jmp .L_cond_end_%d\n", label_id);

        fprintf(cg->output, ".L_cond_false_%d:\n", label_id);
        codegen_expression(cg, false_node);
        if (type_is_fp(common_fp))
            emit_fp_widen_if_needed(cg, false_node->result_type, common_fp);
        else if (common_is_64 && promote_kind(false_node->result_type) == TYPE_INT &&
                 !false_node->is_unsigned)
            fprintf(cg->output, "    movsxd rax, eax\n");
        fprintf(cg->output, ".L_cond_end_%d:\n", label_id);

        TypeKind tk = true_node->result_type;
        TypeKind fk = false_node->result_type;
        int true_is_null  = is_null_pointer_constant(true_node);
        int false_is_null = is_null_pointer_constant(false_node);

        if (tk == TYPE_POINTER && fk == TYPE_POINTER) {
            if (!pointer_types_equal(true_node->full_type, false_node->full_type)) {
                compile_error(
                        "error: conditional operator has incompatible pointer types\n");
            }
            node->result_type = TYPE_POINTER;
            node->full_type   = true_node->full_type;
        } else if (tk == TYPE_POINTER && false_is_null) {
            node->result_type = TYPE_POINTER;
            node->full_type   = true_node->full_type;
        } else if (fk == TYPE_POINTER && true_is_null) {
            node->result_type = TYPE_POINTER;
            node->full_type   = false_node->full_type;
        } else if (type_is_fp(common_fp)) {
            node->result_type = common_fp;
        } else {
            node->result_type = common_arith_kind(promote_kind(tk), promote_kind(fk));
        }
        return;
    }
    if (node->type == AST_COMMA_EXPR) {
        codegen_expression(cg, node->children[0]);
        codegen_expression(cg, node->children[1]);
        node->result_type = node->children[1]->result_type;
        node->full_type   = node->children[1]->full_type;
        return;
    }
    /* Stage 75-04: __builtin_va_start initializes the va_list fields.
     * __builtin_va_end is a no-op per spec.  va_copy and va_arg remain
     * stubs (out of scope for this stage). */
    if (node->type == AST_BUILTIN_VA_START) {
        /* children[0] = ap (va_list local), children[1] = last named param */
        ASTNode *ap_node = node->children[0];
        LocalVar *lv_ap = codegen_find_var(cg, ap_node->value);
        if (!lv_ap) {
            compile_error("error: va_start: 'ap' is not a local variable\n");
        }
        int ap_off = lv_ap->offset;
        /* gp_offset = named_gp_params * 8, already clamped to ≤ 48 */
        int gp_off_val  = cg->variadic_named_gp_params * 8;
        /* fp_offset = 48 + named_xmm_params * 16 (skip past named FP params) */
        int fp_off_val  = 48 + cg->variadic_named_xmm_params * 16;
        /* overflow_arg_area = rbp + 16 + 8 * named_stack_params */
        int overflow_disp = 16 + cg->variadic_named_stack_params * 8;
        /* ap[0].gp_offset (unsigned int, 4 bytes at ap+0) */
        fprintf(cg->output, "    mov dword [rbp - %d], %d\n", ap_off, gp_off_val);
        /* ap[0].fp_offset (unsigned int, 4 bytes at ap+4) */
        fprintf(cg->output, "    mov dword [rbp - %d], %d\n", ap_off - 4, fp_off_val);
        /* ap[0].overflow_arg_area (void *, 8 bytes at ap+8) */
        fprintf(cg->output, "    lea rax, [rbp + %d]\n", overflow_disp);
        fprintf(cg->output, "    mov [rbp - %d], rax\n", ap_off - 8);
        /* ap[0].reg_save_area (void *, 8 bytes at ap+16) */
        fprintf(cg->output, "    lea rax, [rbp - %d]\n", cg->variadic_reg_save_offset);
        fprintf(cg->output, "    mov [rbp - %d], rax\n", ap_off - 16);
        node->result_type = TYPE_VOID;
        return;
    }
    if (node->type == AST_BUILTIN_VA_END) {
        node->result_type = TYPE_VOID;
        return;
    }
    if (node->type == AST_BUILTIN_VA_COPY) {
        /* children[0] = dst (va_list), children[1] = src (va_list) */
        ASTNode *dst_node = node->children[0];
        ASTNode *src_node = node->children[1];
        LocalVar *lv_dst = codegen_find_var(cg, dst_node->value);
        LocalVar *lv_src = codegen_find_var(cg, src_node->value);
        if (!lv_dst || !lv_src) {
            compile_error("error: va_copy: operand is not a local variable\n");
        }
        int dst_off = lv_dst->offset;
        int src_off = lv_src->offset;
        /* Copy 24-byte va_list struct: three 8-byte moves via rax. */
        fprintf(cg->output, "    mov rax, [rbp - %d]\n",  src_off);
        fprintf(cg->output, "    mov [rbp - %d], rax\n",  dst_off);
        fprintf(cg->output, "    mov rax, [rbp - %d]\n",  src_off - 8);
        fprintf(cg->output, "    mov [rbp - %d], rax\n",  dst_off - 8);
        fprintf(cg->output, "    mov rax, [rbp - %d]\n",  src_off - 16);
        fprintf(cg->output, "    mov [rbp - %d], rax\n",  dst_off - 16);
        node->result_type = TYPE_VOID;
        return;
    }
    if (node->type == AST_BUILTIN_VA_ARG) {
        /* Stage 75-06: va_arg codegen for GP register class types.
         * Implements the SysV AMD64 ABI va_arg algorithm for integer
         * and pointer types using the existing va_list layout:
         *   [ap+0]  gp_offset          (unsigned int, 4 bytes)
         *   [ap+8]  overflow_arg_area  (void *, 8 bytes)
         *   [ap+16] reg_save_area      (void *, 8 bytes) */
        Type *arg_type = node->full_type;
        TypeKind kind = arg_type ? arg_type->kind : (TypeKind)node->decl_type;

        /* Reject unsupported types */
        switch (kind) {
        case TYPE_VOID:
        case TYPE_BOOL:
        case TYPE_CHAR:
        case TYPE_SHORT:
            compile_error("error: va_arg: type %s is not supported;"
                          " use int or a larger type\n",
                          type_kind_name(kind));
            return;
        case TYPE_FLOAT:
            /* C99 §6.5.2.2p6: float is always promoted to double in variadic calls.
             * va_arg(ap, float) is undefined behavior; reject it. */
            compile_error("error: va_arg: 'float' is not valid; use 'double'"
                          " (float arguments are promoted to double)\n");
            return;
        case TYPE_STRUCT:
        case TYPE_UNION:
            if (!arg_type || arg_type->size <= 0)
                compile_error("error: va_arg: struct/union type has unknown size\n");
            break;
        case TYPE_ARRAY:
            compile_error("error: va_arg: array types are not supported\n");
            return;
        default:
            break;
        }

        ASTNode *ap_node = node->children[0];
        LocalVar *lv_ap = codegen_find_var(cg, ap_node->value);
        if (!lv_ap) {
            compile_error("error: va_arg: 'ap' is not a local variable\n");
        }
        int ap_off = lv_ap->offset;
        int lbl = cg->label_count++;

        /* Stage 112: va_arg for double uses fp_offset (bytes 4-7 in va_list)
         * and loads from the XMM save area (16-byte slots starting at offset 48).
         * va_arg for GP types uses gp_offset (bytes 0-3). */
        if (kind == TYPE_DOUBLE) {
            /* FP register save area path:
             *   ap+4  = fp_offset (unsigned int)
             *   ap+8  = overflow_arg_area (void *)
             *   ap+16 = reg_save_area (void *)
             * fp_offset >= 176 means all XMM slots exhausted. */
            fprintf(cg->output, "    mov rcx, [rbp - %d]\n", ap_off - 16);
            fprintf(cg->output, "    mov eax, dword [rbp - %d]\n", ap_off - 4);
            fprintf(cg->output, "    cmp eax, 176\n");
            fprintf(cg->output, "    jge .L_va_arg_ovf_%d\n", lbl);

            /* Register path: load from reg_save_area + fp_offset. */
            fprintf(cg->output, "    add rax, rcx\n");
            fprintf(cg->output, "    movsd xmm0, [rax]\n");
            fprintf(cg->output, "    add dword [rbp - %d], 16\n", ap_off - 4);
            fprintf(cg->output, "    jmp .L_va_arg_done_%d\n", lbl);

            /* Overflow path: load from overflow_arg_area. */
            fprintf(cg->output, ".L_va_arg_ovf_%d:\n", lbl);
            fprintf(cg->output, "    mov rax, [rbp - %d]\n", ap_off - 8);
            fprintf(cg->output, "    movsd xmm0, [rax]\n");
            fprintf(cg->output, "    add qword [rbp - %d], 8\n", ap_off - 8);

            fprintf(cg->output, ".L_va_arg_done_%d:\n", lbl);
            node->result_type = TYPE_DOUBLE;
            node->full_type = arg_type;
            return;
        }

        /* Stage 130: struct/union va_arg — SysV AMD64 ABI register classification. */
        if (kind == TYPE_STRUCT || kind == TYPE_UNION) {
            int sz     = arg_type->size;
            int ebs    = struct_reg_eightbytes(arg_type);
            int aligned_sz = (sz + 7) & ~7;
            int temp_off = claim_struct_ret_temp(cg, sz);

            if (ebs == 0) {
                /* MEMORY class: always from overflow_arg_area. */
                fprintf(cg->output, "    mov rdx, [rbp - %d]\n", ap_off - 8);
                fprintf(cg->output, "    lea rcx, [rdx + %d]\n", aligned_sz);
                fprintf(cg->output, "    mov [rbp - %d], rcx\n", ap_off - 8);
                fprintf(cg->output, "    lea rdi, [rbp - %d]\n", temp_off);
                fprintf(cg->output, "    mov rsi, rdx\n");
                emit_struct_copy(cg, sz);
            } else if (ebs == 1) {
                /* Register class, 1 GP eightbyte (size 1–8). */
                fprintf(cg->output, "    mov eax, dword [rbp - %d]\n", ap_off);
                fprintf(cg->output, "    cmp eax, 48\n");
                fprintf(cg->output, "    jae .L_va_arg_ovf_%d\n", lbl);
                fprintf(cg->output, "    mov rcx, [rbp - %d]\n", ap_off - 16);
                fprintf(cg->output, "    lea rdx, [rcx + rax]\n");
                fprintf(cg->output, "    add dword [rbp - %d], 8\n", ap_off);
                fprintf(cg->output, "    jmp .L_va_arg_load_%d\n", lbl);
                fprintf(cg->output, ".L_va_arg_ovf_%d:\n", lbl);
                fprintf(cg->output, "    mov rdx, [rbp - %d]\n", ap_off - 8);
                fprintf(cg->output, "    lea rcx, [rdx + 8]\n");
                fprintf(cg->output, "    mov [rbp - %d], rcx\n", ap_off - 8);
                fprintf(cg->output, ".L_va_arg_load_%d:\n", lbl);
                fprintf(cg->output, "    mov rax, [rdx]\n");
                fprintf(cg->output, "    mov [rbp - %d], rax\n", temp_off);
            } else {
                /* Register class, 2 GP eightbytes (size 9–16).
                 * Both slots must be free: gp_offset <= 32. */
                fprintf(cg->output, "    mov eax, dword [rbp - %d]\n", ap_off);
                fprintf(cg->output, "    cmp eax, 32\n");
                fprintf(cg->output, "    ja .L_va_arg_ovf_%d\n", lbl);
                fprintf(cg->output, "    mov rcx, [rbp - %d]\n", ap_off - 16);
                fprintf(cg->output, "    add rcx, rax\n");
                fprintf(cg->output, "    mov r11, [rcx]\n");
                fprintf(cg->output, "    mov r10, [rcx + 8]\n");
                fprintf(cg->output, "    mov [rbp - %d], r11\n", temp_off);
                fprintf(cg->output, "    mov [rbp - %d], r10\n", temp_off - 8);
                fprintf(cg->output, "    add dword [rbp - %d], 16\n", ap_off);
                fprintf(cg->output, "    jmp .L_va_arg_done_%d\n", lbl);
                fprintf(cg->output, ".L_va_arg_ovf_%d:\n", lbl);
                fprintf(cg->output, "    mov rdx, [rbp - %d]\n", ap_off - 8);
                fprintf(cg->output, "    mov r11, [rdx]\n");
                fprintf(cg->output, "    mov r10, [rdx + 8]\n");
                fprintf(cg->output, "    mov [rbp - %d], r11\n", temp_off);
                fprintf(cg->output, "    mov [rbp - %d], r10\n", temp_off - 8);
                fprintf(cg->output, "    add qword [rbp - %d], %d\n",
                        ap_off - 8, aligned_sz);
                fprintf(cg->output, ".L_va_arg_done_%d:\n", lbl);
            }
            fprintf(cg->output, "    lea rax, [rbp - %d]\n", temp_off);
            node->result_type = kind;
            node->full_type = arg_type;
            return;
        }

        /* GP register class path. */
        /* Load gp_offset; branch to overflow if >= 48 */
        fprintf(cg->output, "    mov eax, dword [rbp - %d]\n", ap_off);
        fprintf(cg->output, "    cmp eax, 48\n");
        fprintf(cg->output, "    jae .L_va_arg_ovf_%d\n", lbl);

        /* GP register save area path: src = reg_save_area + gp_offset */
        fprintf(cg->output, "    mov rcx, [rbp - %d]\n", ap_off - 16);
        fprintf(cg->output, "    lea rdx, [rcx + rax]\n");
        fprintf(cg->output, "    add eax, 8\n");
        fprintf(cg->output, "    mov dword [rbp - %d], eax\n", ap_off);
        fprintf(cg->output, "    jmp .L_va_arg_load_%d\n", lbl);

        /* Overflow stack area path: src = overflow_arg_area */
        fprintf(cg->output, ".L_va_arg_ovf_%d:\n", lbl);
        fprintf(cg->output, "    mov rdx, [rbp - %d]\n", ap_off - 8);
        fprintf(cg->output, "    lea rcx, [rdx + 8]\n");
        fprintf(cg->output, "    mov [rbp - %d], rcx\n", ap_off - 8);

        /* Load the value from [rdx] according to the requested type */
        fprintf(cg->output, ".L_va_arg_load_%d:\n", lbl);
        switch (kind) {
        case TYPE_INT:
            /* 4-byte GP slot: load 4 bytes; zero-extends to rax automatically */
            fprintf(cg->output, "    mov eax, dword [rdx]\n");
            node->result_type = TYPE_INT;
            node->is_unsigned = (arg_type && !arg_type->is_signed) ? 1 : 0;
            break;
        case TYPE_LONG:
        case TYPE_LONG_LONG:
        case TYPE_UNSIGNED_LONG_LONG:
        case TYPE_POINTER:
            /* 8-byte GP slot */
            fprintf(cg->output, "    mov rax, [rdx]\n");
            node->result_type = kind;
            node->is_unsigned = (arg_type && !arg_type->is_signed) ? 1 : 0;
            break;
        default:
            compile_error("error: va_arg: type not in GP register class\n");
            return;
        }
        node->full_type = arg_type;
        return;
    }
    /* Stage 98: compound literal — (type-name){ initializer-list }.
     * node->byte_length holds the rbp-relative stack offset (positive),
     * pre-assigned by scan_expr_compound_literals. */
    if (node->type == AST_COMPOUND_LITERAL) {
        int offset = node->byte_length;
        if (offset == 0) {
            compile_error("error: compound literals at file scope are not yet supported\n");
            return;
        }
        if (node->decl_type == TYPE_STRUCT || node->decl_type == TYPE_UNION) {
            Type *st = node->full_type;
            ASTNode *list = node->children[0];
            int b;
            /* Zero-fill the struct slot. */
            for (b = 0; b < st->size; b++)
                fprintf(cg->output, "    mov byte [rbp - %d], 0\n", offset - b);
            /* Handle union vs struct. */
            if (node->decl_type == TYPE_UNION) {
                if (list->child_count > 0) {
                    ASTNode *child = list->children[0];
                    if (child->type == AST_DESIGNATED_INIT && child->value != NULL) {
                        /* Named member designator. */
                        int found = -1;
                        int fi;
                        for (fi = 0; fi < st->field_count; fi++) {
                            if (strcmp(st->fields[fi].name, child->value) == 0) {
                                found = fi;
                                break;
                            }
                        }
                        if (found != 0) {
                            compile_error("error: union compound literal with non-first member"
                                          " designator not yet supported\n");
                            return;
                        }
                        ASTNode *elem = child->children[0];
                        StructField *f = &st->fields[0];
                        int fsize = f->full_type ? f->full_type->size : type_kind_bytes(f->kind);
                        codegen_expression(cg, elem);
                        int src_is_long = (elem->result_type == TYPE_LONG ||
                                           elem->result_type == TYPE_LONG_LONG ||
                                           elem->result_type == TYPE_UNSIGNED_LONG_LONG ||
                                           elem->result_type == TYPE_POINTER);
                        emit_store_local(cg, offset, fsize, src_is_long);
                    } else if (child->type == AST_DESIGNATED_INIT) {
                        compile_error("error: array index designator in union initializer\n");
                        return;
                    } else {
                        StructField *f = &st->fields[0];
                        int fsize = f->full_type ? f->full_type->size : type_kind_bytes(f->kind);
                        codegen_expression(cg, child);
                        int src_is_long = (child->result_type == TYPE_LONG ||
                                           child->result_type == TYPE_LONG_LONG ||
                                           child->result_type == TYPE_UNSIGNED_LONG_LONG ||
                                           child->result_type == TYPE_POINTER);
                        emit_store_local(cg, offset, fsize, src_is_long);
                    }
                }
            } else {
                emit_local_struct_init(cg, st, offset, list);
            }
            fprintf(cg->output, "    lea rax, [rbp - %d]\n", offset);
            node->result_type = TYPE_POINTER;
            node->full_type = type_pointer(st);
            return;
        }
        if (node->decl_type == TYPE_ARRAY) {
            Type *arr_type = node->full_type;
            ASTNode *list = node->children[0];
            int length = arr_type->length;
            int elem_size = arr_type->base->size;
            int size = arr_type->size;
            Type *elem_type = arr_type->base;
            int b;
            /* Phase 1: zero-fill. */
            for (b = 0; b < size; b++)
                fprintf(cg->output, "    mov byte [rbp - %d], 0\n", offset - b);
            /* Phase 2: cursor-based element initializers. */
            int cur = 0;
            int j;
            for (j = 0; j < list->child_count; j++) {
                ASTNode *child = list->children[j];
                ASTNode *elem;
                if (child->type == AST_DESIGNATED_INIT && child->value == NULL) {
                    int idx = child->byte_length;
                    if (idx < 0 || idx >= length) {
                        compile_error("error: array designator index %d out of bounds\n", idx);
                        return;
                    }
                    cur = idx;
                    elem = child->children[0];
                } else if (child->type == AST_DESIGNATED_INIT) {
                    compile_error("error: member designator in array initializer\n");
                    return;
                } else {
                    elem = child;
                }
                if (cur >= length) {
                    compile_error("error: too many initializers in compound literal\n");
                    return;
                }
                int elem_offset = offset - cur * elem_size;
                if (elem_type && elem_type->kind == TYPE_STRUCT &&
                    elem->type == AST_INITIALIZER_LIST) {
                    emit_local_struct_init(cg, elem_type, elem_offset, elem);
                } else if (elem_type && elem_type->kind == TYPE_ARRAY &&
                           elem->type == AST_INITIALIZER_LIST) {
                    /* Stage 114: nested brace init for sub-array element. */
                    emit_local_array_init(cg, elem_type, elem_offset, elem);
                } else {
                    codegen_expression(cg, elem);
                    if (elem_type && type_is_fp(elem_type->kind)) {
                        emit_fp_widen_if_needed(cg, elem->result_type, elem_type->kind);
                        emit_store_fp_local(cg, elem_offset, elem_type->kind);
                    } else {
                        int src_is_long = (elem->result_type == TYPE_LONG ||
                                           elem->result_type == TYPE_LONG_LONG ||
                                           elem->result_type == TYPE_UNSIGNED_LONG_LONG ||
                                           elem->result_type == TYPE_POINTER);
                        emit_store_local(cg, elem_offset, elem_size, src_is_long);
                    }
                }
                cur++;
            }
            /* Array decays to pointer to first element. */
            fprintf(cg->output, "    lea rax, [rbp - %d]\n", offset);
            node->result_type = TYPE_POINTER;
            node->full_type = type_pointer(elem_type);
            return;
        }
        /* Scalar compound literal: store value on stack, leave value in rax. */
        {
            int sz = type_kind_bytes(node->decl_type);
            ASTNode *init = node->children[0];
            codegen_expression(cg, init);
            int src_is_long = (sz == 8 || node->decl_type == TYPE_LONG ||
                               node->decl_type == TYPE_LONG_LONG ||
                               node->decl_type == TYPE_UNSIGNED_LONG_LONG ||
                               node->decl_type == TYPE_POINTER);
            emit_store_local(cg, offset, sz, src_is_long);
            node->result_type = node->decl_type;
            node->is_unsigned = (node->full_type ? !node->full_type->is_signed : 0);
            return;
        }
    }
}

/*
 * Emit a zero-compare on the result register using the width of
 * `cond`'s result type, so long-typed conditions test all 64 bits
 * instead of just the low 32.
 * Stage 111: FP conditions are converted to 0/1 in rax first.
 */
static void emit_cond_cmp_zero(CodeGen *cg, ASTNode *cond) {
    if (cond && type_is_fp(cond->result_type)) {
        emit_fp_bool_to_rax(cg, cond->result_type);
        fprintf(cg->output, "    cmp eax, 0\n");
    } else if (cond && cond->result_type == TYPE_LONG) {
        fprintf(cg->output, "    cmp rax, 0\n");
    } else {
        fprintf(cg->output, "    cmp eax, 0\n");
    }
}

/*
 * Stage 114: recursively initialize a local array slot from a brace-list.
 * base_offset is the rbp-relative address of the first element of the array.
 * list is an AST_INITIALIZER_LIST.
 * The caller must have already zero-filled the memory region.
 */
static void emit_local_array_init(CodeGen *cg, Type *arr_type, int base_offset,
                                  ASTNode *list) {
    int length   = arr_type->length;
    int elem_size = arr_type->base->size;
    Type *elem_type = arr_type->base;
    int cur = 0;
    int ninit = list ? list->child_count : 0;
    int j;
    for (j = 0; j < ninit; j++) {
        ASTNode *child = list->children[j];
        ASTNode *elem;
        if (child->type == AST_DESIGNATED_INIT && child->value == NULL) {
            int idx = child->byte_length;
            if (idx < 0 || idx >= length) {
                compile_error("error: array designator index %d out of bounds\n", idx);
                return;
            }
            cur = idx;
            elem = child->children[0];
        } else if (child->type == AST_DESIGNATED_INIT) {
            compile_error("error: member designator in array initializer\n");
            return;
        } else {
            elem = child;
        }
        if (cur >= length) {
            compile_error("error: too many initializers in array\n");
            return;
        }
        int elem_offset = base_offset - cur * elem_size;
        if (elem_type && elem_type->kind == TYPE_STRUCT &&
            elem->type == AST_INITIALIZER_LIST) {
            emit_local_struct_init(cg, elem_type, elem_offset, elem);
        } else if (elem_type && elem_type->kind == TYPE_ARRAY &&
                   elem->type == AST_INITIALIZER_LIST) {
            emit_local_array_init(cg, elem_type, elem_offset, elem);
        } else {
            codegen_expression(cg, elem);
            if (elem_type && type_is_fp(elem_type->kind)) {
                emit_fp_widen_if_needed(cg, elem->result_type, elem_type->kind);
                emit_store_fp_local(cg, elem_offset, elem_type->kind);
            } else {
                int src_is_long = (elem->result_type == TYPE_LONG ||
                                   elem->result_type == TYPE_LONG_LONG ||
                                   elem->result_type == TYPE_UNSIGNED_LONG_LONG ||
                                   elem->result_type == TYPE_POINTER);
                emit_store_local(cg, elem_offset, elem_size, src_is_long);
            }
        }
        cur++;
    }
}

/*
 * Stage 44: recursively initialize a local struct slot from a brace-list.
 * base_offset is the rbp-relative address of the first byte of the struct.
 * list is an AST_INITIALIZER_LIST (may have fewer elements than st->field_count).
 * The caller must have already zero-filled the memory region.
 */
static void emit_local_struct_init(CodeGen *cg, Type *st, int base_offset,
                                   ASTNode *list) {
    int ninit = list ? list->child_count : 0;
    int cur_field = 0;
    for (int i = 0; i < ninit; i++) {
        ASTNode *child = list->children[i];
        ASTNode *elem;

        if (child->type == AST_DESIGNATED_INIT && child->value != NULL) {
            /* Member designator: find field by name. */
            int found = -1;
            int fi;
            for (fi = 0; fi < st->field_count; fi++) {
                if (strcmp(st->fields[fi].name, child->value) == 0) {
                    found = fi;
                    break;
                }
            }
            if (found < 0) {
                compile_error(
                    "error: struct has no member named '%s'\n", child->value);
            }
            cur_field = found;
            elem = child->children[0];
        } else if (child->type == AST_DESIGNATED_INIT && child->value == NULL) {
            compile_error(
                "error: array index designator in struct initializer\n");
            return;
        } else {
            elem = child;
        }

        if (cur_field >= st->field_count) {
            compile_error("error: too many initializers for struct\n");
        }

        StructField *f = &st->fields[cur_field];
        int foffset = base_offset - f->offset;
        int fsize   = f->full_type ? f->full_type->size : type_kind_bytes(f->kind);
        cg_mark(elem);

        if (f->kind == TYPE_STRUCT && f->full_type &&
            elem->type == AST_INITIALIZER_LIST) {
            emit_local_struct_init(cg, f->full_type, foffset, elem);
        } else if (f->kind == TYPE_ARRAY && f->full_type &&
                   elem->type == AST_STRING_LITERAL) {
            for (int b = 0; b < fsize && b < elem->byte_length; b++) {
                fprintf(cg->output, "    mov byte [rbp - %d], %d\n",
                        foffset - b, (unsigned char)elem->value[b]);
            }
        } else if (f->kind == TYPE_POINTER) {
            codegen_expression(cg, elem);
            if (elem->result_type != TYPE_POINTER &&
                !is_null_pointer_constant(elem)) {
                compile_error(
                    "error: incompatible field initializer for pointer field '%s'\n",
                    f->name);
            }
            emit_store_local(cg, foffset, fsize, 1);
        } else {
            if (elem->type == AST_STRING_LITERAL) {
                compile_error(
                    "error: incompatible field initializer for field '%s'\n",
                    f->name);
            }
            codegen_expression(cg, elem);
            int src_is_long = (elem->result_type == TYPE_LONG ||
                               elem->result_type == TYPE_LONG_LONG ||
                               elem->result_type == TYPE_UNSIGNED_LONG_LONG ||
                               elem->result_type == TYPE_POINTER);
            emit_store_local(cg, foffset, fsize, src_is_long);
        }
        cur_field++;
    }
}

static long eval_const_init(ASTNode *node, const char *varname) {
    if (node->type == AST_INT_LITERAL)
        return strtol(node->value, NULL, 0);
    if (node->type == AST_CHAR_LITERAL)
        return (long)(unsigned char)node->value[0];
    if (node->type == AST_SIZEOF_TYPE) {
        if (node->full_type)
            return (long)type_size(node->full_type);
        return (long)type_kind_bytes(node->decl_type);
    }
    if (node->type == AST_UNARY_OP && node->child_count == 1) {
        long v = eval_const_init(node->children[0], varname);
        if (strcmp(node->value, "-") == 0) return -v;
        if (strcmp(node->value, "~") == 0) return ~v;
        if (strcmp(node->value, "!") == 0) return !v;
        if (strcmp(node->value, "+") == 0) return v;
    }
    if (node->type == AST_BINARY_OP && node->child_count == 2) {
        long lhs = eval_const_init(node->children[0], varname);
        long rhs = eval_const_init(node->children[1], varname);
        if (strcmp(node->value, "+")  == 0) return lhs + rhs;
        if (strcmp(node->value, "-")  == 0) return lhs - rhs;
        if (strcmp(node->value, "*")  == 0) return lhs * rhs;
        if (strcmp(node->value, "/")  == 0) {
            if (rhs == 0)
                compile_error("error: division by zero in initializer for "
                              "static '%s'\n", varname);
            return lhs / rhs;
        }
        if (strcmp(node->value, "%")  == 0) {
            if (rhs == 0)
                compile_error("error: division by zero in initializer for "
                              "static '%s'\n", varname);
            return lhs % rhs;
        }
        if (strcmp(node->value, "<<") == 0) return lhs << rhs;
        if (strcmp(node->value, ">>") == 0) return lhs >> rhs;
        if (strcmp(node->value, "&")  == 0) return lhs & rhs;
        if (strcmp(node->value, "^")  == 0) return lhs ^ rhs;
        if (strcmp(node->value, "|")  == 0) return lhs | rhs;
        if (strcmp(node->value, "<")  == 0) return lhs <  rhs;
        if (strcmp(node->value, "<=") == 0) return lhs <= rhs;
        if (strcmp(node->value, ">")  == 0) return lhs >  rhs;
        if (strcmp(node->value, ">=") == 0) return lhs >= rhs;
        if (strcmp(node->value, "==") == 0) return lhs == rhs;
        if (strcmp(node->value, "!=") == 0) return lhs != rhs;
        if (strcmp(node->value, "&&") == 0) return (lhs && rhs) ? 1 : 0;
        if (strcmp(node->value, "||") == 0) return (lhs || rhs) ? 1 : 0;
    }
    if (node->type == AST_CONDITIONAL_EXPR && node->child_count == 3) {
        long cond = eval_const_init(node->children[0], varname);
        if (cond)
            return eval_const_init(node->children[1], varname);
        else
            return eval_const_init(node->children[2], varname);
    }
    compile_error(
        "error: initializer for block-scope static '%s' must be a "
        "constant expression\n", varname);
    return 0; /* unreachable */
}

static void codegen_statement(CodeGen *cg, ASTNode *node, int is_main) {
    cg_mark(node);
    emit_debug_line(cg, node->src_file, node->src_line);
    if (node->type == AST_DECLARATION) {
        /* Duplicate check limited to the current scope only — shadowing is allowed. */
        for (int i = cg->scope_start; i < (int)cg->locals.len; i++) {
            LocalVar *lv = (LocalVar *)vec_get(&cg->locals, (size_t)i);
            if (strcmp(lv->name, node->value) == 0) {
                compile_error( "error: duplicate declaration of variable '%s'\n", node->value);
            }
        }
        /* Stage 71: block-scope static variable. */
        if (node->storage_class == SC_STATIC) {
            /* Stage 101: array static. */
            if (node->decl_type == TYPE_ARRAY && node->full_type) {
                ASTNode *init_node = node->child_count > 0 ? node->children[0] : NULL;
                int is_initialized = (init_node != NULL);
                if (init_node != NULL) {
                    int is_string = (node->full_type->base &&
                                     node->full_type->base->kind == TYPE_CHAR &&
                                     init_node->type == AST_STRING_LITERAL);
                    if (init_node->type != AST_INITIALIZER_LIST && !is_string) {
                        compile_error(
                            "error: initializer for block-scope static '%s' "
                            "must be a brace-enclosed constant list\n",
                            node->value);
                    }
                }
                char label[256];
                snprintf(label, sizeof(label), "Lstatic_%s_%d",
                         cg->current_func, cg->label_count++);
                const char *label_ptr = codegen_intern(cg, label);
                LocalVar new_static_lv;
                new_static_lv.name = node->value;
                new_static_lv.offset = 0;
                new_static_lv.size = type_kind_bytes(node->full_type->base->kind);
                new_static_lv.kind = TYPE_ARRAY;
                new_static_lv.full_type = node->full_type;
                new_static_lv.is_const = node->is_const;
                new_static_lv.is_unsigned = 0;
                new_static_lv.is_static = 1;
                new_static_lv.static_label = label_ptr;
                vec_push(&cg->locals, &new_static_lv);
                LocalStaticVar new_sv;
                new_sv.label = label_ptr;
                new_sv.kind = TYPE_ARRAY;
                new_sv.full_type = node->full_type;
                new_sv.size = node->full_type->size;
                new_sv.is_initialized = is_initialized;
                new_sv.init_value = 0;
                new_sv.is_unsigned = 0;
                new_sv.init_node = init_node;
                new_sv.is_label_init = 0;
                new_sv.init_label = NULL;
                vec_push(&cg->local_statics, &new_sv);
                return;
            }
            /* Stage 101: struct/union static. */
            if ((node->decl_type == TYPE_STRUCT || node->decl_type == TYPE_UNION) &&
                node->full_type) {
                if (node->full_type->size == 0) {
                    compile_error(
                        "error: variable '%s' has incomplete %s type\n",
                        node->value, type_kind_name(node->decl_type));
                }
                ASTNode *init_node = node->child_count > 0 ? node->children[0] : NULL;
                int is_initialized = (init_node != NULL);
                if (init_node != NULL &&
                    init_node->type != AST_INITIALIZER_LIST) {
                    compile_error(
                        "error: initializer for block-scope static '%s' "
                        "must be a brace-enclosed constant list\n",
                        node->value);
                }
                char label[256];
                snprintf(label, sizeof(label), "Lstatic_%s_%d",
                         cg->current_func, cg->label_count++);
                const char *label_ptr = codegen_intern(cg, label);
                LocalVar new_static_lv;
                new_static_lv.name = node->value;
                new_static_lv.offset = 0;
                new_static_lv.size = node->full_type->size;
                new_static_lv.kind = node->decl_type;
                new_static_lv.full_type = node->full_type;
                new_static_lv.is_const = node->is_const;
                new_static_lv.is_unsigned = 0;
                new_static_lv.is_static = 1;
                new_static_lv.static_label = label_ptr;
                vec_push(&cg->locals, &new_static_lv);
                LocalStaticVar new_sv;
                new_sv.label = label_ptr;
                new_sv.kind = node->decl_type;
                new_sv.full_type = node->full_type;
                new_sv.size = node->full_type->size;
                new_sv.is_initialized = is_initialized;
                new_sv.init_value = 0;
                new_sv.is_unsigned = 0;
                new_sv.init_node = init_node;
                new_sv.is_label_init = 0;
                new_sv.init_label = NULL;
                vec_push(&cg->local_statics, &new_sv);
                return;
            }
            /* Scalar static: evaluate the initializer as a compile-time constant.
             * Pointer statics may also be initialized from address constants. */
            long init_value = 0;
            int is_initialized = 0;
            ASTNode *addr_init_node = NULL;
            if (node->child_count > 0) {
                ASTNode *init = node->children[0];
                int is_addr_const =
                    (node->decl_type == TYPE_POINTER) &&
                    (init->type == AST_VAR_REF || init->type == AST_ADDR_OF);
                if (is_addr_const) {
                    addr_init_node = init;
                } else {
                    init_value = eval_const_init(init, node->value);
                }
                is_initialized = 1;
            }
            /* Generate a unique label: Lstatic_<func>_<counter>. */
            char label[256];
            snprintf(label, sizeof(label), "Lstatic_%s_%d",
                     cg->current_func, cg->label_count++);
            /* Register in the local variable table so scope and shadowing work.
             * Don't advance stack_offset — statics are not stack-allocated. */
            const char *label_ptr = codegen_intern(cg, label);
            LocalVar new_static_lv;
            new_static_lv.name = node->value;
            new_static_lv.offset = 0;
            new_static_lv.size = type_kind_bytes(node->decl_type);
            new_static_lv.kind = node->decl_type;
            new_static_lv.full_type = node->full_type;
            new_static_lv.is_const = node->is_const;
            new_static_lv.is_unsigned = node->is_unsigned;
            new_static_lv.is_static = 1;
            new_static_lv.static_label = label_ptr;
            vec_push(&cg->locals, &new_static_lv);
            /* Add to the deferred emission pool (.data or .bss). */
            LocalStaticVar new_sv;
            new_sv.label = label_ptr;
            new_sv.kind = node->decl_type;
            new_sv.full_type = node->full_type;
            new_sv.size = type_kind_bytes(node->decl_type);
            new_sv.is_initialized = is_initialized;
            new_sv.init_value = init_value;
            new_sv.is_unsigned = node->is_unsigned;
            new_sv.init_node = addr_init_node;
            new_sv.is_label_init = (addr_init_node != NULL) ? 1 : 0;
            new_sv.init_label = NULL;
            vec_push(&cg->local_statics, &new_sv);
            return;
        }
        /* Stage 13-01: array locals get sized from the array Type
         * (element_size * length) and aligned to the element's
         * natural alignment.
         *
         * Stage 14-06: a `char` array may carry an AST_STRING_LITERAL
         * child as its initializer. The literal's payload bytes are
         * copied into the slot in order, followed by an explicit NUL
         * terminator and zero fill out to the array's declared size.
         * The literal is not added to the .rodata pool — codegen
         * emits per-byte stack stores instead. */
        if ((node->decl_type == TYPE_STRUCT || node->decl_type == TYPE_UNION) &&
            node->full_type) {
            /* Stage 30/32: struct local. Stage 32 adds brace-initializer support.
             * Stage 72: union local — same machinery, first-member init via brace list. */
            if (node->full_type->size == 0) {
                compile_error(
                        "error: variable '%s' has incomplete %s type\n",
                        node->value, type_kind_name(node->decl_type));
            }
            int size = node->full_type->size;
            int align = node->full_type->alignment;
            int offset = codegen_add_var(cg, node->value, size, align,
                                         node->decl_type, node->full_type);
            {
                LocalVar *last_lv = (LocalVar *)vec_get(&cg->locals, cg->locals.len - 1);
                last_lv->is_const = node->is_const;
                last_lv->is_register = (node->storage_class == SC_REGISTER);
            }
            if (node->child_count > 0 &&
                node->children[0]->type == AST_INITIALIZER_LIST) {
                /* Zero-fill the entire slot first, then store provided values.
                 * For unions, only the first member is initialized. */
                for (int b = 0; b < size; b++) {
                    fprintf(cg->output, "    mov byte [rbp - %d], 0\n", offset - b);
                }
                if (node->decl_type == TYPE_UNION) {
                    /* First-member initialization: initialize only the first field. */
                    ASTNode *list = node->children[0];
                    if (list->child_count > 1) {
                        compile_error(
                                "error: too many initializers for union '%s'\n",
                                node->value);
                    }
                    if (list->child_count == 1 && node->full_type->field_count > 0) {
                        StructField *f = &node->full_type->fields[0];
                        int fsize = f->full_type ? f->full_type->size
                                                 : type_kind_bytes(f->kind);
                        ASTNode *elem = list->children[0];
                        codegen_expression(cg, elem);
                        int src_is_long = (elem->result_type == TYPE_LONG ||
                                           elem->result_type == TYPE_LONG_LONG ||
                                           elem->result_type == TYPE_UNSIGNED_LONG_LONG ||
                                           elem->result_type == TYPE_POINTER);
                        emit_store_local(cg, offset, fsize, src_is_long);
                    }
                } else {
                    emit_local_struct_init(cg, node->full_type, offset,
                                           node->children[0]);
                }
            } else if (node->child_count > 0) {
                /* struct/union T d = c — copy from another value of the same type. */
                ASTNode *init = node->children[0];
                if (init->type == AST_VAR_REF &&
                    codegen_find_var(cg, init->value)) {
                    LocalVar *src = codegen_find_var(cg, init->value);
                    if (src->kind != node->decl_type || !src->full_type) {
                        compile_error( "error: %s initializer must be a %s variable\n",
                                type_kind_name(node->decl_type),
                                type_kind_name(node->decl_type));
                    }
                    if (src->full_type != node->full_type) {
                        compile_error( "error: incompatible %s types in initializer for '%s'\n",
                                type_kind_name(node->decl_type), node->value);
                    }
                    for (int b = 0; b < size; b++) {
                        fprintf(cg->output, "    movzx eax, byte [rbp - %d]\n", src->offset - b);
                        fprintf(cg->output, "    mov [rbp - %d], al\n", offset - b);
                    }
                } else {
                    /* Stage 91-01: initialize from a struct rvalue (function
                     * call, member, dereference, global, ...). */
                    Type *st = emit_struct_addr(cg, init);
                    if (!st || st != node->full_type) {
                        compile_error( "error: incompatible %s types in initializer for '%s'\n",
                                type_kind_name(node->decl_type), node->value);
                    }
                    fprintf(cg->output, "    mov rsi, rax\n");
                    fprintf(cg->output, "    lea rdi, [rbp - %d]\n", offset);
                    emit_struct_copy(cg, size);
                }
            }
            return;
        }
        if (node->decl_type == TYPE_ARRAY) {
            int size = node->full_type->size;
            int elem_size = node->full_type->base->size;
            int align = node->full_type->base->alignment;
            int length = node->full_type->length;
            int offset = codegen_add_var(cg, node->value, size, align,
                                         node->decl_type, node->full_type);
            {
                LocalVar *last_lv = (LocalVar *)vec_get(&cg->locals, cg->locals.len - 1);
                last_lv->is_const = node->is_const;
                last_lv->is_register = (node->storage_class == SC_REGISTER);
            }
            if (node->child_count > 0 &&
                node->children[0]->type == AST_INITIALIZER_LIST) {
                /* Stage 32/97: brace-initializer list.
                 * Phase 1: zero-fill the entire array unconditionally.
                 * Phase 2: apply initializers with a current-index cursor
                 *          (supporting designated index elements). */
                ASTNode *list = node->children[0];
                Type *elem_type = node->full_type->base;
                int b;
                for (b = 0; b < size; b++)
                    fprintf(cg->output, "    mov byte [rbp - %d], 0\n",
                            offset - b);
                int cur = 0;
                int j;
                for (j = 0; j < list->child_count; j++) {
                    ASTNode *child = list->children[j];
                    ASTNode *elem;
                    if (child->type == AST_DESIGNATED_INIT &&
                        child->value == NULL) {
                        /* Array index designator. */
                        int idx = child->byte_length;
                        if (idx < 0 || idx >= length) {
                            compile_error(
                                "error: array designator index %d out of bounds\n",
                                idx);
                        }
                        cur = idx;
                        elem = child->children[0];
                    } else if (child->type == AST_DESIGNATED_INIT) {
                        compile_error(
                            "error: member designator in array initializer\n");
                        return;
                    } else {
                        elem = child;
                    }
                    if (cur >= length) {
                        compile_error(
                            "error: too many initializers for array '%s'\n",
                            node->value);
                    }
                    int elem_offset = offset - cur * elem_size;
                    if (elem_type && elem_type->kind == TYPE_STRUCT &&
                        elem->type == AST_INITIALIZER_LIST) {
                        /* Struct element: slot already zeroed; recurse. */
                        emit_local_struct_init(cg, elem_type, elem_offset, elem);
                    } else if (elem_type && elem_type->kind == TYPE_ARRAY &&
                               elem->type == AST_INITIALIZER_LIST) {
                        /* Stage 114: nested brace init for sub-array element. */
                        emit_local_array_init(cg, elem_type, elem_offset, elem);
                    } else {
                        codegen_expression(cg, elem);
                        if (elem_type && type_is_fp(elem_type->kind)) {
                            emit_fp_widen_if_needed(cg, elem->result_type, elem_type->kind);
                            emit_store_fp_local(cg, elem_offset, elem_type->kind);
                        } else {
                            int src_is_long = (elem->result_type == TYPE_LONG ||
                                               elem->result_type == TYPE_LONG_LONG ||
                                               elem->result_type == TYPE_UNSIGNED_LONG_LONG ||
                                               elem->result_type == TYPE_POINTER);
                            emit_store_local(cg, elem_offset, elem_size, src_is_long);
                        }
                    }
                    cur++;
                }
            } else if (node->child_count > 0) {
                /* String-literal initializer path (existing). */
                ASTNode *str = node->children[0];
                for (int i = 0; i < size; i++) {
                    unsigned char b = (i < str->byte_length)
                        ? (unsigned char)str->value[i]
                        : 0;
                    fprintf(cg->output,
                            "    mov byte [rbp - %d], %d\n",
                            offset - i, b);
                }
            }
            return;
        }
        /* Stage 109: float/double local variable. */
        if (type_is_fp(node->decl_type)) {
            int fp_size = type_kind_bytes(node->decl_type);
            int fp_offset = codegen_add_var(cg, node->value, fp_size, fp_size,
                                            node->decl_type, node->full_type);
            {
                LocalVar *last_lv = (LocalVar *)vec_get(&cg->locals, cg->locals.len - 1);
                last_lv->is_const = node->is_const;
                last_lv->is_register = (node->storage_class == SC_REGISTER);
            }
            if (node->child_count > 0) {
                codegen_expression(cg, node->children[0]);
                TypeKind init_kind = node->children[0]->result_type;
                emit_fp_widen_if_needed(cg, init_kind, node->decl_type);
                emit_store_fp_local(cg, fp_offset, node->decl_type);
            }
            return;
        }
        int size = type_kind_bytes(node->decl_type);
        int offset = codegen_add_var(cg, node->value, size, size,
                                     node->decl_type, node->full_type);
        {
            LocalVar *last_lv = (LocalVar *)vec_get(&cg->locals, cg->locals.len - 1);
            last_lv->is_const = node->is_const;
            last_lv->is_unsigned = node->is_unsigned;
            last_lv->is_register = (node->storage_class == SC_REGISTER);
        }
        if (node->child_count > 0) {
            codegen_expression(cg, node->children[0]);
            TypeKind init_kind = node->children[0]->result_type;
            /* Stage 12-06: the integer literal `0` is a null pointer
             * constant when the LHS is a pointer; accept it without
             * the integer-vs-pointer rejection. `mov eax, 0` already
             * zero-extends rax, so the 8-byte store path stores the
             * correct null address. */
            int rhs_is_null_ptr = (node->decl_type == TYPE_POINTER &&
                                   is_null_pointer_constant(node->children[0]));
            /* Stage 12-05: pointer/non-pointer mismatches in an init
             * expression are rejected here. When both sides are
             * pointers, the chains must agree exactly. */
            if (!rhs_is_null_ptr &&
                (node->decl_type == TYPE_POINTER || init_kind == TYPE_POINTER)) {
                if (node->decl_type != TYPE_POINTER) {
                    compile_error(
                            "error: variable '%s' assigning pointer to non pointer\n",
                            node->value);
                }
                if (init_kind != TYPE_POINTER) {
                    compile_error(
                            "error: variable '%s' assigning non pointer to pointer\n",
                            node->value);
                }
                if (!pointer_types_assignable(node->full_type,
                                              node->children[0]->full_type)) {
                    compile_error(
                            "error: variable '%s' incompatible pointer type in initializer\n",
                            node->value);
                }
                /* Stage 66: warn when initializer discards const qualifier. */
                if (node->full_type && node->full_type->base &&
                    node->children[0]->full_type && node->children[0]->full_type->base &&
                    node->children[0]->full_type->base->is_const &&
                    !node->full_type->base->is_const) {
                    codegen_warn_const_discard(cg, "initialization of", node->value);
                }
            }
            /* Pointer values live in the full rax already (lea / 8-byte
             * load), so they take the same store path as long values
             * without the movsxd widening step. A null pointer constant
             * also takes the 8-byte path so the full slot is written.
             * Stage 40: unsigned 32-bit values are already zero-extended
             * in rax by x86-64 semantics, so also skip movsxd. */
            int rhs_is_long = (init_kind == TYPE_LONG ||
                               init_kind == TYPE_LONG_LONG ||
                               init_kind == TYPE_UNSIGNED_LONG_LONG ||
                               init_kind == TYPE_POINTER ||
                               rhs_is_null_ptr ||
                               (size == 8 && node->children[0]->is_unsigned));
            /* Stage 63: _Bool initializer normalizes any nonzero value to 1. */
            if (node->decl_type == TYPE_BOOL)
                emit_bool_normalize(cg, rhs_is_long);
            emit_store_local(cg, offset, size, rhs_is_long);
        }
    } else if (node->type == AST_DECL_LIST) {
        for (int i = 0; i < node->child_count; i++) {
            codegen_statement(cg, node->children[i], is_main);
        }
    } else if (node->type == AST_RETURN_STATEMENT) {
        if (node->child_count == 0) {
            /* bare return; — only valid in void functions */
            if (cg->current_return_type != TYPE_VOID) {
                compile_error(
                        "error: empty return statement in non-void function '%s'\n",
                        cg->current_func);
            }
            if (cg->has_frame) {
                fprintf(cg->output, "    mov r12, [rbp - 16]\n");
                fprintf(cg->output, "    mov r13, [rbp - 24]\n");
                fprintf(cg->output, "    mov r14, [rbp - 32]\n");
                fprintf(cg->output, "    mov r15, [rbp - 40]\n");
                fprintf(cg->output, "    mov rbx, [rbp - 8]\n");
                fprintf(cg->output, "    mov rsp, rbp\n");
                fprintf(cg->output, "    pop rbp\n");
            }
            fprintf(cg->output, "    ret\n");
        } else {
            /* return with expression */
            if (cg->current_return_type == TYPE_VOID) {
                compile_error(
                        "error: void function '%s' cannot return a value\n",
                        cg->current_func);
            }
            /* Reject using a void function call result as a return value. */
            if (node->children[0]->type == AST_FUNCTION_CALL &&
                node->children[0]->decl_type == TYPE_VOID) {
                compile_error(
                        "error: cannot use void function result as return value\n");
            }
            /* Stage 91-01: returning a struct/union by value. Get the source
             * struct's address, then either load its eightbyte(s) into rax:rdx
             * (register class, <=16 bytes) or copy it into the hidden return
             * buffer and leave the buffer pointer in rax (memory class). */
            if (is_struct_or_union_kind(cg->current_return_type)) {
                Type *st = emit_struct_addr(cg, node->children[0]);
                int sz = cg->current_return_full_type
                             ? cg->current_return_full_type->size
                             : (st ? st->size : 0);
                if (sz > 16) {
                    fprintf(cg->output, "    mov rsi, rax\n");
                    fprintf(cg->output, "    mov rdi, [rbp - %d]\n",
                            cg->current_sret_offset);
                    emit_struct_copy(cg, sz);
                    fprintf(cg->output, "    mov rax, [rbp - %d]\n",
                            cg->current_sret_offset);
                } else {
                    fprintf(cg->output, "    mov r11, rax\n");
                    fprintf(cg->output, "    mov rax, [r11]\n");
                    if (sz > 8)
                        fprintf(cg->output, "    mov rdx, [r11 + 8]\n");
                }
                if (cg->has_frame) {
                    fprintf(cg->output, "    mov r12, [rbp - 16]\n");
                    fprintf(cg->output, "    mov r13, [rbp - 24]\n");
                    fprintf(cg->output, "    mov r14, [rbp - 32]\n");
                    fprintf(cg->output, "    mov r15, [rbp - 40]\n");
                    fprintf(cg->output, "    mov rbx, [rbp - 8]\n");
                    fprintf(cg->output, "    mov rsp, rbp\n");
                    fprintf(cg->output, "    pop rbp\n");
                }
                fprintf(cg->output, "    ret\n");
                return;
            }
            /* Stage 12-06: a return of the literal `0` from a pointer
             * function is a null pointer constant; accept it before the
             * integer-vs-pointer match enforced below. `mov eax, 0`
             * already zero-extends to rax, so the value in the return
             * register is the null address. */
            int ret_is_null_ptr = (cg->current_return_type == TYPE_POINTER &&
                                   is_null_pointer_constant(node->children[0]));
            codegen_expression(cg, node->children[0]);
            TypeKind src_kind = node->children[0]->result_type;
            TypeKind dst_kind = cg->current_return_type;
            /* Stage 12-05: when either side is a pointer, no integer
             * conversion applies — enforce strict type matching instead.
             * The pointer value is already in the full rax. */
            if (ret_is_null_ptr) {
                /* null pointer constant: no conversion needed */
            } else if (dst_kind == TYPE_POINTER || src_kind == TYPE_POINTER) {
                if (dst_kind != TYPE_POINTER) {
                    compile_error(
                            "error: function '%s' returning pointer from non pointer function\n",
                            cg->current_func);
                }
                if (src_kind != TYPE_POINTER) {
                    compile_error(
                            "error: function '%s' returning non pointer; expected pointer\n",
                            cg->current_func);
                }
                /* Stage 38: void* return is compatible with any object pointer return type,
                 * and any object pointer is compatible with a void* return type. */
                if (!pointer_types_assignable(node->children[0]->full_type,
                                              cg->current_return_full_type) &&
                    !pointer_types_assignable(cg->current_return_full_type,
                                              node->children[0]->full_type)) {
                    if (!pointer_types_equal(node->children[0]->full_type,
                                             cg->current_return_full_type)) {
                        compile_error(
                                "error: function '%s' returning incorrect pointer type\n",
                                cg->current_func);
                    }
                }
            } else {
                /* Convert the result to the function's declared return type
                 * before placing it in the return register. Narrowing to int
                 * is implicit (eax already holds the low 32 bits of rax); all
                 * other size changes emit an explicit sign-extend. */
                emit_convert(cg, src_kind, dst_kind);
            }
            /* Stage 14-07: main now returns normally so the gcc-linked
             * crt0 / __libc_start_main can call libc `exit`, which runs
             * stdio cleanup (notably flushing buffered `puts` output to
             * non-TTY stdouts). The exit code in eax becomes
             * __libc_start_main's return-from-main value, which it then
             * passes to exit. */
            if (cg->has_frame) {
                fprintf(cg->output, "    mov r12, [rbp - 16]\n");
                fprintf(cg->output, "    mov r13, [rbp - 24]\n");
                fprintf(cg->output, "    mov r14, [rbp - 32]\n");
                fprintf(cg->output, "    mov r15, [rbp - 40]\n");
                fprintf(cg->output, "    mov rbx, [rbp - 8]\n");
                fprintf(cg->output, "    mov rsp, rbp\n");
                fprintf(cg->output, "    pop rbp\n");
            }
            fprintf(cg->output, "    ret\n");
        }
    } else if (node->type == AST_IF_STATEMENT) {
        int label_id = cg->label_count++;
        codegen_expression(cg, node->children[0]);
        emit_cond_cmp_zero(cg, node->children[0]);
        if (node->child_count == 3) {
            /* if/else */
            fprintf(cg->output, "    je .L_else_%d\n", label_id);
            codegen_statement(cg, node->children[1], is_main);
            fprintf(cg->output, "    jmp .L_end_%d\n", label_id);
            fprintf(cg->output, ".L_else_%d:\n", label_id);
            codegen_statement(cg, node->children[2], is_main);
            fprintf(cg->output, ".L_end_%d:\n", label_id);
        } else {
            /* if without else */
            fprintf(cg->output, "    je .L_end_%d\n", label_id);
            codegen_statement(cg, node->children[1], is_main);
            fprintf(cg->output, ".L_end_%d:\n", label_id);
        }
    } else if (node->type == AST_WHILE_STATEMENT) {
        int label_id = cg->label_count++;
        {
            BreakFrame bf;
            bf.break_label = label_id;
            bf.continue_label = label_id;
            vec_push(&cg->break_stack, &bf);
        }
        cg->break_depth++;
        fprintf(cg->output, ".L_while_start_%d:\n", label_id);
        fprintf(cg->output, ".L_continue_%d:\n", label_id);
        codegen_expression(cg, node->children[0]);
        emit_cond_cmp_zero(cg, node->children[0]);
        fprintf(cg->output, "    je .L_while_end_%d\n", label_id);
        codegen_statement(cg, node->children[1], is_main);
        fprintf(cg->output, "    jmp .L_while_start_%d\n", label_id);
        fprintf(cg->output, ".L_while_end_%d:\n", label_id);
        fprintf(cg->output, ".L_break_%d:\n", label_id);
        vec_pop(&cg->break_stack);
        cg->break_depth--;
    } else if (node->type == AST_DO_WHILE_STATEMENT) {
        /* children: [0]=body, [1]=condition. Body always runs at least once;
         * continue jumps to the condition check, not to the top of the body. */
        int label_id = cg->label_count++;
        {
            BreakFrame bf;
            bf.break_label = label_id;
            bf.continue_label = label_id;
            vec_push(&cg->break_stack, &bf);
        }
        cg->break_depth++;
        fprintf(cg->output, ".L_do_start_%d:\n", label_id);
        codegen_statement(cg, node->children[0], is_main);
        fprintf(cg->output, ".L_continue_%d:\n", label_id);
        codegen_expression(cg, node->children[1]);
        emit_cond_cmp_zero(cg, node->children[1]);
        fprintf(cg->output, "    jne .L_do_start_%d\n", label_id);
        fprintf(cg->output, ".L_do_end_%d:\n", label_id);
        fprintf(cg->output, ".L_break_%d:\n", label_id);
        vec_pop(&cg->break_stack);
        cg->break_depth--;
    } else if (node->type == AST_FOR_STATEMENT) {
        /* children: [0]=init, [1]=condition, [2]=update, [3]=body (any may be NULL except body) */
        int label_id = cg->label_count++;
        {
            BreakFrame bf;
            bf.break_label = label_id;
            bf.continue_label = label_id;
            vec_push(&cg->break_stack, &bf);
        }
        cg->break_depth++;
        /* Save scope: variables declared in the for-init are scoped to the loop. */
        int saved_scope_start = cg->scope_start;
        int saved_local_count = (int)cg->locals.len;
        cg->scope_start = (int)cg->locals.len;
        if (node->children[0]) {
            /* Stage 76: init may be a declaration or an expression. */
            if (node->children[0]->type == AST_DECLARATION ||
                node->children[0]->type == AST_DECL_LIST) {
                codegen_statement(cg, node->children[0], is_main);
            } else {
                codegen_expression(cg, node->children[0]);
            }
        }
        fprintf(cg->output, ".L_for_start_%d:\n", label_id);
        if (node->children[1]) {
            codegen_expression(cg, node->children[1]);
            emit_cond_cmp_zero(cg, node->children[1]);
            fprintf(cg->output, "    je .L_for_end_%d\n", label_id);
        }
        codegen_statement(cg, node->children[3], is_main);
        fprintf(cg->output, ".L_continue_%d:\n", label_id);
        if (node->children[2]) {
            codegen_expression(cg, node->children[2]);
        }
        fprintf(cg->output, "    jmp .L_for_start_%d\n", label_id);
        fprintf(cg->output, ".L_for_end_%d:\n", label_id);
        fprintf(cg->output, ".L_break_%d:\n", label_id);
        vec_pop(&cg->break_stack);
        cg->break_depth--;
        /* Pop for-scope variables. */
        cg->locals.len = (size_t)saved_local_count;
        cg->scope_start = saved_scope_start;
    } else if (node->type == AST_SWITCH_STATEMENT) {
        /* children: [0]=controlling expression, [1]=body statement.
         * Pre-walk the body to collect every case/default label
         * (stopping at nested switches), evaluate the expression once,
         * spill it to the stack, emit a linear compare-and-branch
         * dispatch, then emit the body as ordinary statements. When a
         * case/default node is visited during emission it looks up its
         * pre-assigned label via the innermost SwitchCtx. `break`
         * targets the switch-end label. */
        int label_id = cg->label_count++;
        {
            /* Stage 95-12: init the embedded entries Vec BEFORE the push.
             * vec_push bit-copies the struct (a move of the Vec's data
             * pointer) into the stack slot; the local must not also free it. */
            SwitchCtx new_ctx;
            vec_init(&new_ctx.entries, sizeof(SwitchLabel));
            new_ctx.default_label = -1;
            vec_push(&cg->switch_stack, &new_ctx);
        }
        cg->switch_depth++;
        SwitchCtx *ctx = (SwitchCtx *)vec_get(&cg->switch_stack, cg->switch_depth - 1);
        ASTNode *body = node->children[1];
        collect_switch_labels(cg, body, ctx);

        codegen_expression(cg, node->children[0]);
        fprintf(cg->output, "    push rax\n");
        cg->push_depth++;

        /* Stage 121: use 64-bit reload and compare for long/long long
         * discriminants; 32-bit is correct for int/char/short (promoted). */
        TypeKind disc_kind = node->children[0]->result_type;
        int disc_is_64 = (disc_kind == TYPE_LONG ||
                          disc_kind == TYPE_LONG_LONG ||
                          disc_kind == TYPE_UNSIGNED_LONG_LONG);

        for (int i = 0; i < (int)ctx->entries.len; i++) {
            SwitchLabel *entry = (SwitchLabel *)vec_get(&ctx->entries, i);
            ASTNode *label_node = entry->node;
            if (label_node->type == AST_CASE_SECTION) {
                if (disc_is_64) {
                    /* Defect 2A: cmp r64 only takes a sign-extended imm32,
                     * so wider case values go through rcx. */
                    const char *cv = label_node->children[0]->value;
                    long v = strtol(cv, NULL, 0);
                    fprintf(cg->output, "    mov rax, [rsp]\n");
                    if (v < -2147483647L - 1 || v > 2147483647L) {
                        fprintf(cg->output, "    mov rcx, %s\n", cv);
                        fprintf(cg->output, "    cmp rax, rcx\n");
                    } else {
                        fprintf(cg->output, "    cmp rax, %s\n", cv);
                    }
                } else {
                    fprintf(cg->output, "    mov eax, [rsp]\n");
                    fprintf(cg->output, "    cmp eax, %s\n",
                            label_node->children[0]->value);
                }
                fprintf(cg->output, "    je .L_switch_sec_%d\n",
                        entry->label);
            }
        }
        if (ctx->default_label != -1) {
            fprintf(cg->output, "    jmp .L_switch_sec_%d\n", ctx->default_label);
        } else {
            fprintf(cg->output, "    jmp .L_switch_end_%d\n", label_id);
        }

        {
            BreakFrame bf;
            bf.break_label = label_id;
            bf.continue_label = -1;
            vec_push(&cg->break_stack, &bf);
        }
        cg->break_depth++;

        codegen_statement(cg, body, is_main);

        cg->switch_depth--;
        /* Stage 95-12: release the inner label table before popping the
         * SwitchCtx (vec_pop only decrements len; it does not free the
         * embedded Vec), otherwise each switch leaks its label table.
         * Re-fetch the live top element: emitting the body may have pushed
         * (and popped) nested switches, which can reallocate switch_stack
         * and leave the earlier `ctx` pointer dangling. */
        SwitchCtx *top = (SwitchCtx *)vec_get(&cg->switch_stack,
                                              cg->switch_stack.len - 1);
        vec_free(&top->entries);
        vec_pop(&cg->switch_stack);
        vec_pop(&cg->break_stack);
        cg->break_depth--;

        fprintf(cg->output, ".L_switch_end_%d:\n", label_id);
        fprintf(cg->output, ".L_break_%d:\n", label_id);
        fprintf(cg->output, "    add rsp, 8\n");
        cg->push_depth--;
    } else if (node->type == AST_CASE_SECTION) {
        /* children: [0]=int_literal, [1]=inner statement. The label
         * was pre-assigned by collect_switch_labels when the
         * enclosing switch was emitted; look it up and emit, then
         * fall through to the inner statement. */
        SwitchCtx *ctx = (SwitchCtx *)vec_get(&cg->switch_stack, cg->switch_depth - 1);
        int lbl = switch_lookup_label(ctx, node);
        fprintf(cg->output, ".L_switch_sec_%d:\n", lbl);
        if (node->child_count > 1) {
            codegen_statement(cg, node->children[1], is_main);
        }
    } else if (node->type == AST_DEFAULT_SECTION) {
        /* children: [0]=inner statement. */
        SwitchCtx *ctx = (SwitchCtx *)vec_get(&cg->switch_stack, cg->switch_depth - 1);
        int lbl = switch_lookup_label(ctx, node);
        fprintf(cg->output, ".L_switch_sec_%d:\n", lbl);
        if (node->child_count > 0) {
            codegen_statement(cg, node->children[0], is_main);
        }
    } else if (node->type == AST_LABEL_STATEMENT) {
        fprintf(cg->output, ".L_usr_%s_%s:\n", cg->current_func, node->value);
        if (node->child_count > 0) {
            codegen_statement(cg, node->children[0], is_main);
        }
    } else if (node->type == AST_GOTO_STATEMENT) {
        if (!user_label_defined(cg, node->value)) {
            compile_error( "error: undefined label '%s' in function '%s'\n",
                    node->value, cg->current_func);
        }
        fprintf(cg->output, "    jmp .L_usr_%s_%s\n",
                cg->current_func, node->value);
    } else if (node->type == AST_BREAK_STATEMENT) {
        BreakFrame *bfp = (BreakFrame *)vec_get(&cg->break_stack,
                                                (size_t)(cg->break_depth - 1));
        int id = bfp->break_label;
        fprintf(cg->output, "    jmp .L_break_%d\n", id);
    } else if (node->type == AST_CONTINUE_STATEMENT) {
        /* Walk down the break stack to the nearest loop (switches set
         * continue_label = -1). Parser enforces that `continue` appears
         * only inside a loop, so a valid entry is always found. */
        int id = -1;
        for (int i = cg->break_depth - 1; i >= 0; i--) {
            BreakFrame *bfi = (BreakFrame *)vec_get(&cg->break_stack, (size_t)i);
            if (bfi->continue_label != -1) {
                id = bfi->continue_label;
                break;
            }
        }
        fprintf(cg->output, "    jmp .L_continue_%d\n", id);
    } else if (node->type == AST_BLOCK) {
        int saved_scope_start = cg->scope_start;
        int saved_local_count = (int)cg->locals.len;
        cg->scope_start = (int)cg->locals.len;
        for (int i = 0; i < node->child_count; i++) {
            codegen_statement(cg, node->children[i], is_main);
        }
        /* Pop variables declared in this scope — they are no longer visible. */
        cg->locals.len = (size_t)saved_local_count;
        cg->scope_start = saved_scope_start;
    } else if (node->type == AST_EXPRESSION_STMT) {
        codegen_expression(cg, node->children[0]);
    } else if (node->type == AST_TYPEDEF_DECL) {
        /* Stage 28-01: typedef declarations generate no code. */
    }
}

static void codegen_function(CodeGen *cg, ASTNode *node) {
    if (node->type == AST_FUNCTION_DECL) {
        int is_main = (strcmp(node->value, "main") == 0);

        /* Function children: zero or more AST_PARAM followed by an
         * optional AST_BLOCK body. A pure declaration has no body and
         * emits no code. */
        int num_params = 0;
        while (num_params < node->child_count &&
               node->children[num_params]->type == AST_PARAM) {
            num_params++;
        }
        if (num_params == node->child_count) {
            return;
        }
        ASTNode *body = node->children[num_params];

        /* Reset per-function symbol table */
        cg->locals.len = 0;
        cg->stack_offset = 40;  /* Stage 127: [rbp-8]=rbx, [rbp-16..40]=r12-r15 */
        cg->scope_start = 0;
        cg->push_depth = 0;
        vec_clear(&cg->user_labels);
        cg->current_func = node->value;
        cg->current_return_type = node->decl_type;
        /* Stage 91-01: a struct/union return (either class) records its full
         * type so the return statement knows the object's size. */
        cg->current_return_full_type =
            (node->decl_type == TYPE_POINTER ||
             is_struct_or_union_kind(node->decl_type)) ? node->full_type : NULL;
        cg->current_sret_offset = 0;

        /* Pre-walk the body to collect user labels; rejects duplicates. */
        collect_user_labels(cg, body);

        /* Stage 91-01/112: does the prologue need special binding?
         * True for: struct/union value parameter, memory-class return, or FP parameter. */
        int prologue_struct = return_is_memory_struct(node);
        for (int i = 0; i < num_params; i++) {
            TypeKind pt = node->children[i]->decl_type;
            if (is_struct_or_union_kind(pt) || type_is_fp(pt))
                prologue_struct = 1;
        }

        /* Compute stack space. Stage 91-01: a struct value parameter reserves
         * its rounded size (register-class) — memory-class struct params are
         * referenced in place and cost nothing; a memory-class return reserves
         * 8 bytes for the saved hidden pointer; struct-returning calls in the
         * body reserve a scratch region for their result temporaries.
         * Stage 112: variadic functions reserve 176 bytes for the register save
         * area: 48 (6 GP) + 128 (8 XMM) = 176.
         * rbp mod 16 = 0 (call + push rbp = 16 bytes, restoring alignment), so
         * xmm0 slot at [rbp-176+48]=[rbp-128] has (0-128) mod 16 = 0. Aligned. */
        int param_bytes = 0;
        for (int i = 0; i < num_params; i++) {
            ASTNode *p = node->children[i];
            if (is_struct_or_union_kind(p->decl_type) && p->full_type) {
                param_bytes += (p->full_type->size + 7) & ~7;
            } else {
                param_bytes += 8;
            }
        }
        int sret_bytes = return_is_memory_struct(node) ? 8 : 0;
        int scratch_bytes = compute_struct_ret_bytes(cg, body);
        /* Stage 98: include stack space for compound literals in expression trees. */
        int compound_lit_bytes = compute_compound_literal_bytes(body);
        int stack_size = param_bytes + compute_decl_bytes(body) + compound_lit_bytes +
                         scratch_bytes + sret_bytes + 40; /* Stage 127: rbx + r12-r15 save slots */
        if (node->is_variadic) {
            /* Stage 122: the rbx slot shifts the save-area base by 8; add 8 bytes
             * of alignment padding so the variadic register save area starts at an
             * offset ≡ 0 mod 16 (required for movaps on the XMM slots). */
            stack_size += 8;
            stack_size += 176;
        }
        if (stack_size % 16 != 0)
            stack_size = (stack_size + 15) & ~15;

        /* Function label and prologue. Stage 14-07: always emit
         * `push rbp; mov rbp, rsp` so rsp is 16-byte aligned inside
         * the function regardless of how it was entered. With the
         * stage-14-07 link change (gcc -no-pie), `_start` calls
         * `main` so rsp is 8 mod 16 at main entry; the unconditional
         * push rbp restores 16-byte alignment that SysV AMD64
         * requires at every internal call site (notably libc calls
         * such as `puts` that use SSE-aligned loads). The
         * `sub rsp, N` is still elided when there are no locals. */
        /* Stage 23: static functions have internal linkage — omit `global`. */
        emit_debug_line(cg, node->src_file, node->src_line);
        if (node->storage_class != SC_STATIC)
            fprintf(cg->output, "global %s%s\n", sp(cg), node->value);
        fprintf(cg->output, "%s%s:\n", sp(cg), node->value);
        cg->has_frame = 1;
        fprintf(cg->output, "    push rbp\n");
        fprintf(cg->output, "    mov rbp, rsp\n");
        if (stack_size > 0) {
            fprintf(cg->output, "    sub rsp, %d\n", stack_size);
        }
        /* Stage 122/127: save callee-saved registers rbx and r12-r15. */
        fprintf(cg->output, "    mov [rbp - 8], rbx\n");
        fprintf(cg->output, "    mov [rbp - 16], r12\n");
        fprintf(cg->output, "    mov [rbp - 24], r13\n");
        fprintf(cg->output, "    mov [rbp - 32], r14\n");
        fprintf(cg->output, "    mov [rbp - 40], r15\n");

        /* Stage 75-04/112: variadic function register save area.
         * Reserve 176 bytes: 48 for 6 GP regs + 128 for 8 XMM regs (no padding needed).
         * Save all 6 GP and all 8 XMM argument registers so va_start can use them.
         * Layout (reg_save_area = rbp - rso):
         *   [rso+0..+40]   rdi..r9 (6 × 8 bytes, GP regs)
         *   [rso+48..+160] xmm0..xmm7 (8 × 16 bytes, XMM regs, 16-byte aligned) */
        if (node->is_variadic) {
            int named_gp = 0, named_xmm = 0;
            int i;
            for (i = 0; i < num_params; i++) {
                if (type_is_fp(node->children[i]->decl_type))
                    named_xmm++;
                else
                    named_gp++;
            }
            /* Stage 122: round to 16 before adding the save area so
             * XMM slots (16-byte movaps) remain 16-byte aligned.
             * With stack_offset = 8 (rbx slot), this adds 8 bytes of pad. */
            if (cg->stack_offset % 16 != 0)
                cg->stack_offset = (cg->stack_offset + 15) & ~15;
            cg->stack_offset += 176;
            cg->variadic_reg_save_offset    = cg->stack_offset;
            cg->variadic_named_gp_params    = named_gp < 6 ? named_gp : 6;
            cg->variadic_named_xmm_params   = named_xmm < 8 ? named_xmm : 8;
            cg->variadic_named_stack_params = named_gp > 6 ? named_gp - 6 : 0;
            int rso = cg->variadic_reg_save_offset;
            /* Save GP registers. */
            fprintf(cg->output, "    mov [rbp - %d], rdi\n", rso);
            fprintf(cg->output, "    mov [rbp - %d], rsi\n", rso - 8);
            fprintf(cg->output, "    mov [rbp - %d], rdx\n", rso - 16);
            fprintf(cg->output, "    mov [rbp - %d], rcx\n", rso - 24);
            fprintf(cg->output, "    mov [rbp - %d], r8\n",  rso - 32);
            fprintf(cg->output, "    mov [rbp - %d], r9\n",  rso - 40);
            /* Save XMM registers (16 bytes each, movaps requires 16-byte alignment). */
            fprintf(cg->output, "    movaps [rbp - %d], xmm0\n", rso - 48);
            fprintf(cg->output, "    movaps [rbp - %d], xmm1\n", rso - 64);
            fprintf(cg->output, "    movaps [rbp - %d], xmm2\n", rso - 80);
            fprintf(cg->output, "    movaps [rbp - %d], xmm3\n", rso - 96);
            fprintf(cg->output, "    movaps [rbp - %d], xmm4\n", rso - 112);
            fprintf(cg->output, "    movaps [rbp - %d], xmm5\n", rso - 128);
            fprintf(cg->output, "    movaps [rbp - %d], xmm6\n", rso - 144);
            fprintf(cg->output, "    movaps [rbp - %d], xmm7\n", rso - 160);
        } else {
            cg->variadic_reg_save_offset    = 0;
            cg->variadic_named_gp_params    = 0;
            cg->variadic_named_xmm_params   = 0;
            cg->variadic_named_stack_params = 0;
        }

        /* Stage 91-01: reserve the struct-return scratch region (above the
         * parameter/local area) and, for a memory-class return, an 8-byte slot
         * holding the hidden return pointer (rdi at entry). */
        cg->struct_ret_scratch_cursor = cg->stack_offset;
        if (scratch_bytes > 0)
            cg->stack_offset += scratch_bytes;
        if (return_is_memory_struct(node)) {
            cg->stack_offset += 8;
            cg->current_sret_offset = cg->stack_offset;
            fprintf(cg->output, "    mov [rbp - %d], rdi\n", cg->current_sret_offset);
        }

        /*
         * Parameters share the outermost body scope (scope_start stays at 0).
         * A body-level declaration that collides with a parameter name is
         * rejected by the existing duplicate-detection check in
         * codegen_statement for AST_DECLARATION.
         *
         * Each parameter's stack slot is sized for its declared type;
         * the store uses the correspondingly-sized sub-register of the
         * SysV AMD64 argument register so the full declared width is
         * preserved and nothing above it is touched.
         */

        /* Stage 124: inject __func__ predefined identifier (C99 §6.4.2.2).
         * Acts as: static const char __func__[] = "function-name";
         * Stored as a LocalStaticVar (emitted to .data) plus a LocalVar
         * with is_static=1 so AST_VAR_REF emits lea rax, [rel label]. */
        {
            const char *func_name = node->value;
            int func_name_len = (int)strlen(func_name);
            char label_buf[256];
            snprintf(label_buf, sizeof(label_buf), "Lstatic_%s___func__%d",
                     func_name, cg->label_count++);
            const char *func_label = codegen_intern(cg, label_buf);

            ASTNode *str = ast_new(AST_STRING_LITERAL, func_name);
            str->byte_length = func_name_len + 1;

            LocalStaticVar func_sv;
            func_sv.label        = func_label;
            func_sv.kind         = TYPE_ARRAY;
            func_sv.full_type    = type_array(type_char(), func_name_len + 1);
            func_sv.size         = func_name_len + 1;
            func_sv.is_initialized = 1;
            func_sv.init_value   = 0;
            func_sv.is_unsigned  = 0;
            func_sv.init_node    = str;
            func_sv.is_label_init = 0;
            func_sv.init_label   = NULL;
            vec_push(&cg->local_statics, &func_sv);

            LocalVar func_lv;
            func_lv.name         = "__func__";
            func_lv.offset       = 0;
            func_lv.size         = 8;
            func_lv.kind         = TYPE_ARRAY;
            func_lv.full_type    = func_sv.full_type;
            func_lv.is_const     = 1;
            func_lv.is_unsigned  = 0;
            func_lv.is_static    = 1;
            func_lv.static_label = func_label;
            vec_push(&cg->locals, &func_lv);
        }

        if (!prologue_struct) {
        int reg_params = num_params < 6 ? num_params : 6;
        for (int i = 0; i < reg_params; i++) {
            /* Stage 75-01: unnamed params in variadic definitions are ignored. */
            if (node->children[i]->value[0] == '\0') continue;
            TypeKind pt = node->children[i]->decl_type;
            int sz = type_kind_bytes(pt);
            int offset = codegen_add_var(cg, node->children[i]->value, sz, sz,
                                         pt, node->children[i]->full_type);
            {
                LocalVar *last_lv = (LocalVar *)vec_get(&cg->locals, cg->locals.len - 1);
                last_lv->is_unsigned = node->children[i]->is_unsigned;
            }
            const char *reg;
            switch (sz) {
            case 1: reg = param_regs_8[i];  break;
            case 2: reg = param_regs_16[i]; break;
            case 8: reg = param_regs_64[i]; break;
            case 4:
            default: reg = param_regs_32[i]; break;
            }
            fprintf(cg->output, "    mov [rbp - %d], %s\n", offset, reg);
        }
        /* Stage 68: params 7+ arrive as stack arguments at [rbp + 16 + (i-6)*8].
         * Copy each into a local slot so the rest of codegen uses uniform
         * negative-rbp-offset access for all parameters. */
        for (int i = 6; i < num_params; i++) {
            /* Stage 75-01: unnamed params in variadic definitions are ignored. */
            if (node->children[i]->value[0] == '\0') continue;
            TypeKind pt = node->children[i]->decl_type;
            int sz = type_kind_bytes(pt);
            int offset = codegen_add_var(cg, node->children[i]->value, sz, sz,
                                         pt, node->children[i]->full_type);
            {
                LocalVar *last_lv = (LocalVar *)vec_get(&cg->locals, cg->locals.len - 1);
                last_lv->is_unsigned = node->children[i]->is_unsigned;
            }
            int src = 16 + (i - 6) * 8;
            switch (sz) {
            case 1:
                if (node->children[i]->is_unsigned)
                    fprintf(cg->output, "    movzx eax, byte [rbp + %d]\n", src);
                else
                    fprintf(cg->output, "    movsx eax, byte [rbp + %d]\n", src);
                break;
            case 2:
                if (node->children[i]->is_unsigned)
                    fprintf(cg->output, "    movzx eax, word [rbp + %d]\n", src);
                else
                    fprintf(cg->output, "    movsx eax, word [rbp + %d]\n", src);
                break;
            case 8:
                fprintf(cg->output, "    mov rax, [rbp + %d]\n", src);
                break;
            case 4:
            default:
                fprintf(cg->output, "    mov eax, [rbp + %d]\n", src);
                break;
            }
            emit_store_local(cg, offset, sz, sz == 8 ? 1 : 0);
        }
        } else {
            /* Stage 91-01: struct-by-value-aware parameter binding driven by the
             * shared SysV layout. Register-passed parameters are bound first
             * (plain stores, no register clobbering); stack-passed parameters
             * are bound second, since copying them clobbers rdi/rsi/rcx. */
            CallLayout L;
            compute_call_layout(&L, node, num_params, NULL, NULL, cg);
            /* Pass A: register-passed parameters. */
            for (int i = 0; i < num_params; i++) {
                ASTNode *p = node->children[i];
                ArgSlot *s = &L.items[i];
                if (p->value[0] == '\0' || s->mem) continue;
                if (is_struct_or_union_kind(p->decl_type)) {
                    int slot = (p->full_type->size + 7) & ~7;
                    int align = p->full_type->alignment < 8 ? 8 : p->full_type->alignment;
                    int off = codegen_add_var(cg, p->value, slot, align,
                                              p->decl_type, p->full_type);
                    {
                        LocalVar *last_lv = (LocalVar *)vec_get(&cg->locals, cg->locals.len - 1);
                        last_lv->is_unsigned = 0;
                    }
                    fprintf(cg->output, "    mov [rbp - %d], %s\n", off, arg_regs[s->gp_start]);
                    if (s->gp_count == 2)
                        fprintf(cg->output, "    mov [rbp - %d], %s\n", off - 8,
                                arg_regs[s->gp_start + 1]);
                } else if (s->xmm_idx >= 0) {
                    /* Stage 112: FP parameter from XMM register. */
                    int sz = type_kind_bytes(p->decl_type);
                    int off = codegen_add_var(cg, p->value, sz, sz, p->decl_type, p->full_type);
                    {
                        LocalVar *last_lv = (LocalVar *)vec_get(&cg->locals, cg->locals.len - 1);
                        last_lv->is_unsigned = 0;
                    }
                    if (p->decl_type == TYPE_FLOAT)
                        fprintf(cg->output, "    movss [rbp - %d], xmm%d\n",
                                off, s->xmm_idx);
                    else
                        fprintf(cg->output, "    movsd [rbp - %d], xmm%d\n",
                                off, s->xmm_idx);
                } else {
                    int sz = type_kind_bytes(p->decl_type);
                    int off = codegen_add_var(cg, p->value, sz, sz, p->decl_type, p->full_type);
                    {
                        LocalVar *last_lv = (LocalVar *)vec_get(&cg->locals, cg->locals.len - 1);
                        last_lv->is_unsigned = p->is_unsigned;
                    }
                    const char *reg;
                    int gi = s->gp_start;
                    switch (sz) {
                    case 1: reg = param_regs_8[gi];  break;
                    case 2: reg = param_regs_16[gi]; break;
                    case 8: reg = param_regs_64[gi]; break;
                    case 4:
                    default: reg = param_regs_32[gi]; break;
                    }
                    fprintf(cg->output, "    mov [rbp - %d], %s\n", off, reg);
                }
            }
            /* Pass B: stack-passed parameters (incoming at [rbp+16+stack_off]). */
            for (int i = 0; i < num_params; i++) {
                ASTNode *p = node->children[i];
                ArgSlot *s = &L.items[i];
                if (p->value[0] == '\0' || !s->mem) continue;
                int src = 16 + s->stack_off;
                if (is_struct_or_union_kind(p->decl_type)) {
                    /* Memory-class struct: copy the caller's stack copy into a
                     * local slot so the callee owns a private, mutable copy. */
                    int sz = p->full_type->size;
                    int slot = (sz + 7) & ~7;
                    int align = p->full_type->alignment < 8 ? 8 : p->full_type->alignment;
                    int off = codegen_add_var(cg, p->value, slot, align,
                                              p->decl_type, p->full_type);
                    {
                        LocalVar *last_lv = (LocalVar *)vec_get(&cg->locals, cg->locals.len - 1);
                        last_lv->is_unsigned = 0;
                    }
                    fprintf(cg->output, "    lea rsi, [rbp + %d]\n", src);
                    fprintf(cg->output, "    lea rdi, [rbp - %d]\n", off);
                    emit_struct_copy(cg, sz);
                } else if (type_is_fp(p->decl_type)) {
                    /* Stage 112: FP stack parameter (overflowed beyond xmm7). */
                    int sz = type_kind_bytes(p->decl_type);
                    int off = codegen_add_var(cg, p->value, sz, sz, p->decl_type, p->full_type);
                    {
                        LocalVar *last_lv = (LocalVar *)vec_get(&cg->locals, cg->locals.len - 1);
                        last_lv->is_unsigned = 0;
                    }
                    if (p->decl_type == TYPE_FLOAT) {
                        fprintf(cg->output, "    movss xmm0, [rbp + %d]\n", src);
                        fprintf(cg->output, "    movss [rbp - %d], xmm0\n", off);
                    } else {
                        fprintf(cg->output, "    movsd xmm0, [rbp + %d]\n", src);
                        fprintf(cg->output, "    movsd [rbp - %d], xmm0\n", off);
                    }
                } else {
                    int sz = type_kind_bytes(p->decl_type);
                    int off = codegen_add_var(cg, p->value, sz, sz, p->decl_type, p->full_type);
                    {
                        LocalVar *last_lv = (LocalVar *)vec_get(&cg->locals, cg->locals.len - 1);
                        last_lv->is_unsigned = p->is_unsigned;
                    }
                    if (sz == 1) {
                        if (p->is_unsigned)
                            fprintf(cg->output, "    movzx eax, byte [rbp + %d]\n", src);
                        else
                            fprintf(cg->output, "    movsx eax, byte [rbp + %d]\n", src);
                    } else if (sz == 2) {
                        if (p->is_unsigned)
                            fprintf(cg->output, "    movzx eax, word [rbp + %d]\n", src);
                        else
                            fprintf(cg->output, "    movsx eax, word [rbp + %d]\n", src);
                    } else if (sz == 8) {
                        fprintf(cg->output, "    mov rax, [rbp + %d]\n", src);
                    } else {
                        fprintf(cg->output, "    mov eax, [rbp + %d]\n", src);
                    }
                    emit_store_local(cg, off, sz, sz == 8 ? 1 : 0);
                }
            }
        }

        /* Stage 98: pre-assign stack offsets to all compound literals in the
         * function body so they are available before any code is emitted. */
        scan_expr_compound_literals(cg, body);

        /* Generate body statements directly — the function body acts as the outermost scope. */
        for (int i = 0; i < body->child_count; i++) {
            codegen_statement(cg, body->children[i], is_main);
        }

        /* Void functions and main() get an implicit epilogue so falling off
         * the end returns cleanly.  C99 §5.1.2.2.3: reaching } of main is
         * equivalent to return 0.  For other non-void functions the behaviour
         * is undefined; we don't emit a spurious ret.
         * Skip the epilogue when the last statement is already a return so we
         * don't emit unreachable dead code after an explicit `ret`. */
        {
            int last_is_return = body->child_count > 0 &&
                body->children[body->child_count - 1]->type == AST_RETURN_STATEMENT;
            if ((node->decl_type == TYPE_VOID || is_main) && !last_is_return) {
                if (is_main)
                    fprintf(cg->output, "    mov eax, 0\n");
                fprintf(cg->output, "    mov r12, [rbp - 16]\n");
                fprintf(cg->output, "    mov r13, [rbp - 24]\n");
                fprintf(cg->output, "    mov r14, [rbp - 32]\n");
                fprintf(cg->output, "    mov r15, [rbp - 40]\n");
                fprintf(cg->output, "    mov rbx, [rbp - 8]\n");
                fprintf(cg->output, "    mov rsp, rbp\n");
                fprintf(cg->output, "    pop rbp\n");
                fprintf(cg->output, "    ret\n");
            }
        }
    }
}

/*
 * Stage 14-03: emit the static-data section after every function has
 * been written. Each pooled AST_STRING_LITERAL becomes a `Lstr<N>`
 * label followed by a `db` line listing the payload bytes followed by
 * a NUL terminator. Empty literals collapse to `db 0`. The section is
 * skipped entirely when no literals were collected.
 */
static void codegen_emit_string_pool(CodeGen *cg) {
    if (cg->string_pool.len == 0) return;
    fprintf(cg->output, "section .rodata\n");
    for (int i = 0; i < (int)cg->string_pool.len; i++) {
        ASTNode **s_ptr = (ASTNode **)vec_get(&cg->string_pool, (size_t)i);
        ASTNode *s = *s_ptr;
        /* Stage 14-05: byte count is taken from the AST node's
         * byte_length, which the parser stamps from the lexer's
         * decoded count. This is required because the decoded payload
         * may contain embedded NULs (from the `\0` escape) and
         * `full_type` was already rewritten to `char *` during the
         * expression-time array-to-pointer decay. */
        int byte_len = s->byte_length;
        fprintf(cg->output, "Lstr%d:\n", i);
        fprintf(cg->output, "    db ");
        for (int j = 0; j < byte_len; j++) {
            fprintf(cg->output, "%d, ", (unsigned char)s->value[j]);
        }
        fprintf(cg->output, "0\n");
    }
}

/* Stage 109/110: emit all float/double literals pooled in cg->fp_literals
 * and the Stage-110 sign-bit mask constants (when used) into .rodata.
 * Lfc<N>: DD/DQ for numeric literals; Lfp_smask_f32/f64 for sign masks. */
static void codegen_emit_fp_literals(CodeGen *cg) {
    int need_section = (cg->fp_literals.len > 0 ||
                        cg->fp_sign_mask_f32_emitted ||
                        cg->fp_sign_mask_f64_emitted ||
                        cg->fp_one_f64_emitted ||
                        cg->fp_one_f32_emitted);
    if (!need_section) return;
    fprintf(cg->output, "section .rodata\n");
    for (int i = 0; i < (int)cg->fp_literals.len; i++) {
        FpLiteral *fp = (FpLiteral *)vec_get(&cg->fp_literals, (size_t)i);
        const char *raw = fp->raw_text;
        size_t rlen = strlen(raw);
        const char *dir = (fp->is_double) ? "dq" : "dd";
        if (rlen > 0 && (raw[rlen-1] == 'f' || raw[rlen-1] == 'F')) {
            fprintf(cg->output, "Lfc%d: %s %.*s\n",
                    fp->label, dir, (int)(rlen-1), raw);
        } else {
            fprintf(cg->output, "Lfc%d: %s %s\n",
                    fp->label, dir, raw);
        }
    }
    /* Stage 110: sign-bit mask constants for FP unary minus.
     * xorps/xorpd require 16-byte-aligned memory operands and read 16 bytes,
     * so each mask is padded to 16 bytes and preceded by align 16. */
    if (cg->fp_sign_mask_f32_emitted)
        fprintf(cg->output,
                "align 16\n"
                "Lfp_smask_f32: dd 0x80000000, 0, 0, 0\n");
    if (cg->fp_sign_mask_f64_emitted)
        fprintf(cg->output,
                "align 16\n"
                "Lfp_smask_f64: dq 0x8000000000000000, 0\n");
    /* Stage 120: 1.0 constants for FP ++/-- on struct members.
     * addsd/subsd and addss/subss take m64/m32 operands with no alignment
     * requirement, so no align 16 padding is needed. */
    if (cg->fp_one_f64_emitted)
        fprintf(cg->output,
                "Lfp_one_f64: dq 0x3FF0000000000000\n");
    if (cg->fp_one_f32_emitted)
        fprintf(cg->output,
                "Lfp_one_f32: dd 0x3F800000\n");
}

/*
 * Stage 14-07: a function whose AST_FUNCTION_DECL has no trailing
 * AST_BLOCK is a pure declaration (parameters only). Used to decide
 * whether to emit an `extern <name>` directive for the linker.
 */
static int function_has_body(ASTNode *func) {
    if (!func) return 0;
    for (int i = func->child_count - 1; i >= 0; i--) {
        if (func->children[i]->type == AST_BLOCK) return 1;
    }
    return 0;
}

/*
 * Stage 14-07: scan the translation unit for an AST_FUNCTION_DECL
 * with the given name that carries a body. Used to suppress
 * `extern` emission for functions that have a forward declaration
 * AND a definition in the same TU.
 */
static int tu_has_definition_for(ASTNode *tu, const char *name) {
    if (!tu) return 0;
    for (int i = 0; i < tu->child_count; i++) {
        ASTNode *c = tu->children[i];
        if (c->type == AST_FUNCTION_DECL &&
            strcmp(c->value, name) == 0 &&
            function_has_body(c)) {
            return 1;
        }
    }
    return 0;
}

/*
 * Stage 14-07: emit `extern <name>` directives for every function
 * that is declared but never defined in this translation unit, so
 * NASM marks the symbol as undefined and the linker resolves it
 * (e.g. against libc's `puts`). Multiple non-defining declarations
 * of the same name collapse to a single `extern` line.
 */
static void codegen_emit_externs(CodeGen *cg, ASTNode *tu) {
    /* Extern function declarations */
    for (int i = 0; i < tu->child_count; i++) {
        ASTNode *c = tu->children[i];
        if (c->type != AST_FUNCTION_DECL) continue;
        if (function_has_body(c)) continue;
        if (tu_has_definition_for(tu, c->value)) continue;
        int already_emitted = 0;
        for (int k = 0; k < i; k++) {
            ASTNode *p = tu->children[k];
            if (p->type == AST_FUNCTION_DECL &&
                !function_has_body(p) &&
                strcmp(p->value, c->value) == 0) {
                already_emitted = 1;
                break;
            }
        }
        if (already_emitted) continue;
        fprintf(cg->output, "extern %s%s\n", sp(cg), c->value);
    }
    /* Stage 84: extern object declarations (e.g. stdin/stdout/stderr).
     * Stage 92: suppress the `extern` directive when the same object is
     * also defined in this translation unit (e.g. a header declares
     * `extern int g`, the .c defines `int g = 0;`). Emitting both an
     * `extern` and a label definition makes NASM reject the symbol as
     * "inconsistently redefined". Collapse repeated externs to one line. */
    for (int i = 0; i < (int)cg->globals.len; i++) {
        GlobalVar *gi = (GlobalVar *)vec_get(&cg->globals, (size_t)i);
        if (!gi->is_extern) continue;
        int suppress = 0;
        for (int k = 0; k < (int)cg->globals.len; k++) {
            GlobalVar *gk = (GlobalVar *)vec_get(&cg->globals, (size_t)k);
            if (k == i) continue;
            if (strcmp(gk->name, gi->name) != 0) continue;
            /* a definition elsewhere, or an already-emitted earlier extern */
            if (!gk->is_extern || k < i) {
                suppress = 1;
                break;
            }
        }
        if (suppress) continue;
        fprintf(cg->output, "extern %s%s\n", sp(cg), gi->name);
    }
}

/*
 * Stage 22-01: map a TypeKind to its NASM .bss reserve directive mnemonic.
 * Pointer and long use resq (8 bytes); int uses resd (4 bytes); short uses
 * resw (2 bytes); char uses resb (1 byte).
 */
static const char *bss_res_directive(TypeKind kind) {
    switch (kind) {
    case TYPE_CHAR:               return "resb";
    case TYPE_SHORT:              return "resw";
    case TYPE_FLOAT:              return "resd";
    case TYPE_LONG_LONG:
    case TYPE_UNSIGNED_LONG_LONG:
    case TYPE_LONG:
    case TYPE_DOUBLE:
    case TYPE_POINTER:            return "resq";
    case TYPE_INT:
    default:                      return "resd";
    }
}

/*
 * Stage 22-01/22-02: register a file-scope AST_DECLARATION in the global table.
 * Stage 22-02: if the declaration has a child node it carries a constant
 * initializer; the value is extracted and the global is marked initialized
 * (→ .data).  Uninitialized globals (→ .bss) have is_initialized == 0.
 */
static void codegen_add_global(CodeGen *cg, ASTNode *decl) {
    /* Stage 126: tentative definitions — if a GlobalVar with this name already
     * exists, skip (if no initializer) or update it in-place (if has initializer). */
    GlobalVar *existing_gv = codegen_find_global(cg, decl->value);
    if (existing_gv) {
        if (decl->child_count == 0) {
            /* No initializer: tentative definition or extern-only re-declaration.
             * If new decl is SC_NONE, upgrade extern reference to a local tentative def. */
            if (decl->storage_class == SC_NONE && existing_gv->is_extern)
                existing_gv->is_extern = 0;
            return;
        }
        /* Has initializer: promote the existing entry to a full definition.
         * Also clear is_extern and update the type (e.g. extern int arr[]
         * has length=0; the definition carries the real length). */
        existing_gv->is_initialized = 0;
        existing_gv->init_value = 0;
        existing_gv->is_label_init = 0;
        existing_gv->init_label = NULL;
        existing_gv->init_label_is_internal = 0;
        existing_gv->init_node = NULL;
        existing_gv->is_extern = (decl->storage_class == SC_EXTERN);
        existing_gv->is_static_linkage = (decl->storage_class == SC_STATIC);
        existing_gv->full_type = decl->full_type;
        if (decl->decl_type == TYPE_ARRAY && decl->full_type)
            existing_gv->size = decl->full_type->base
                                ? type_kind_bytes(decl->full_type->base->kind) : 4;
        else
            existing_gv->size = type_kind_bytes(decl->decl_type);
        GlobalVar *gv = existing_gv;
        if (decl->child_count > 0) {
            ASTNode *init = decl->children[0];
            if (init->type == AST_FLOAT_LITERAL) {
                gv->init_label = init->value;
                gv->is_label_init = 0;
                gv->is_initialized = 1;
            } else if (init->type == AST_INT_LITERAL) {
                long v = strtol(init->value, NULL, 0);
                if (gv->kind == TYPE_FLOAT || gv->kind == TYPE_DOUBLE) {
                    char fp_buf[64];
                    if (gv->kind == TYPE_FLOAT) {
                        float fv = (float)v;
                        snprintf(fp_buf, sizeof(fp_buf), "%.9g", (double)fv);
                    } else {
                        double dv = (double)v;
                        snprintf(fp_buf, sizeof(fp_buf), "%.17g", dv);
                    }
                    if (!strchr(fp_buf, '.') && !strchr(fp_buf, 'e') && !strchr(fp_buf, 'E')) {
                        int flen = (int)strlen(fp_buf);
                        fp_buf[flen] = '.'; fp_buf[flen+1] = '0'; fp_buf[flen+2] = '\0';
                    }
                    gv->init_label = codegen_intern(cg, fp_buf);
                    gv->is_label_init = 0;
                    gv->is_initialized = 1;
                } else {
                    gv->init_value = (gv->kind == TYPE_BOOL) ? (v != 0 ? 1 : 0) : v;
                    gv->is_initialized = 1;
                }
            } else if (init->type == AST_CHAR_LITERAL) {
                gv->init_value = (long)(unsigned char)init->value[0];
                gv->is_initialized = 1;
            } else {
                gv->init_value = 0;
                gv->init_node = init;
                gv->is_initialized = 1;
            }
        }
        return;
    }

    GlobalVar new_gv;
    GlobalVar *gv = &new_gv;
    gv->name = decl->value;
    gv->kind = decl->decl_type;
    gv->full_type = decl->full_type;
    if (decl->decl_type == TYPE_ARRAY && decl->full_type) {
        gv->size = decl->full_type->base
                   ? type_kind_bytes(decl->full_type->base->kind)
                   : 4;
    } else {
        gv->size = type_kind_bytes(decl->decl_type);
    }
    gv->is_initialized = 0;
    gv->init_value = 0;
    gv->is_label_init = 0;
    gv->init_label = NULL;
    gv->init_label_is_internal = 0;
    gv->is_const = decl->is_const;
    gv->is_unsigned = decl->is_unsigned;
    gv->init_node = NULL;
    gv->is_extern = (decl->storage_class == SC_EXTERN);
    gv->is_static_linkage = (decl->storage_class == SC_STATIC);
    if (decl->child_count > 0) {
        ASTNode *init = decl->children[0];
        if (init->type == AST_FLOAT_LITERAL) {
            /* Stage 109: float/double global initialized from FP literal.
             * Store the raw text in init_label for codegen_emit_data to
             * emit as DD or DQ with the decimal value for NASM to encode. */
            gv->init_label = init->value;
            gv->is_label_init = 0;
            gv->is_initialized = 1;
        } else if (init->type == AST_INT_LITERAL) {
            long v = strtol(init->value, NULL, 0);
            if (gv->kind == TYPE_FLOAT || gv->kind == TYPE_DOUBLE) {
                /* Stage 125: integer literal initializing a float/double global.
                 * Emit via init_label so NASM encodes IEEE 754, not raw integer bits. */
                char fp_buf[64];
                if (gv->kind == TYPE_FLOAT) {
                    float fv = (float)v;
                    snprintf(fp_buf, sizeof(fp_buf), "%.9g", (double)fv);
                } else {
                    double dv = (double)v;
                    snprintf(fp_buf, sizeof(fp_buf), "%.17g", dv);
                }
                if (!strchr(fp_buf, '.') && !strchr(fp_buf, 'e') && !strchr(fp_buf, 'E')) {
                    int flen = (int)strlen(fp_buf);
                    fp_buf[flen] = '.'; fp_buf[flen+1] = '0'; fp_buf[flen+2] = '\0';
                }
                gv->init_label = codegen_intern(cg, fp_buf);
                gv->is_label_init = 0;
                gv->is_initialized = 1;
            } else {
                gv->init_value = (gv->kind == TYPE_BOOL) ? (v != 0 ? 1 : 0) : v;
                gv->is_initialized = 1;
            }
        } else if (init->type == AST_CHAR_LITERAL) {
            long v = (long)(unsigned char)init->value[0];
            gv->init_value = (gv->kind == TYPE_BOOL) ? (v != 0 ? 1 : 0) : v;
            gv->is_initialized = 1;
        } else if (init->type == AST_VAR_REF) {
            /* Stage 25-02: function-pointer global initialized from a
             * function designator — store the symbol name for .data emit. */
            gv->init_label = init->value;
            gv->is_label_init = 1;
            gv->is_initialized = 1;
        } else if (gv->kind == TYPE_ARRAY && init->type == AST_STRING_LITERAL) {
            /* Stage 43: char s[] = "abc" — char array from string literal. */
            gv->init_node = init;
            gv->is_initialized = 1;
        } else if (gv->kind == TYPE_POINTER && init->type == AST_STRING_LITERAL) {
            /* Stage 43: char *s = "abc" — pointer initialized from string
             * literal.  Add the literal to the string pool now so its label
             * is assigned before codegen_emit_data runs. */
            int idx = (int)cg->string_pool.len;
            vec_push(&cg->string_pool, &init);
            {
                char tmp[64];
                snprintf(tmp, sizeof(tmp), "Lstr%d", idx);
                gv->init_label = codegen_intern(cg, tmp);
            }
            gv->is_label_init = 1;
            gv->init_label_is_internal = 1;
            gv->is_initialized = 1;
        } else if (gv->kind == TYPE_ARRAY && init->type == AST_INITIALIZER_LIST) {
            /* Stage 43: int values[] = {10,20,30} or char *names[] = {...}. */
            gv->init_node = init;
            gv->is_initialized = 1;
        } else if ((gv->kind == TYPE_STRUCT || gv->kind == TYPE_UNION) &&
                   init->type == AST_INITIALIZER_LIST) {
            /* Stage 44/72: struct/union global initialized from brace list. */
            gv->init_node = init;
            gv->is_initialized = 1;
        } else if (gv->kind == TYPE_POINTER && init->type == AST_ADDR_OF) {
            /* Address-constant initializer: &global or &global[N]. */
            gv->init_node = init;
            gv->is_initialized = 1;
        } else if (gv->kind == TYPE_POINTER && init->type == AST_COMPOUND_LITERAL) {
            /* Stage 124: file-scope compound literal decaying to pointer,
             * e.g. int *p = (int[]){1,2,3}. */
            gv->init_node = init;
            gv->is_initialized = 1;
        } else if (gv->kind == TYPE_POINTER && init->type == AST_CAST &&
                   init->child_count > 0 &&
                   init->children[0]->type == AST_INT_LITERAL &&
                   strcmp(init->children[0]->value, "0") == 0) {
            /* Stage 163: null pointer constant cast, e.g. (void *)0 from NULL
             * when defined as ((void *)0) in system stddef.h. Emits as 0. */
            gv->init_value = 0;
            gv->is_initialized = 1;
        }
    }
    vec_push(&cg->globals, gv);
}

/*
 * Stage 22-02: map a TypeKind to its NASM .data initialized directive.
 */
static const char *data_init_directive(TypeKind kind) {
    switch (kind) {
    case TYPE_BOOL:
    case TYPE_CHAR:               return "db";
    case TYPE_SHORT:              return "dw";
    case TYPE_FLOAT:              return "dd";
    case TYPE_LONG_LONG:
    case TYPE_UNSIGNED_LONG_LONG:
    case TYPE_LONG:
    case TYPE_DOUBLE:
    case TYPE_POINTER:            return "dq";
    case TYPE_INT:
    default:                      return "dd";
    }
}

/* Stage 114: forward declaration — emit_global_struct is defined below. */
static void emit_global_struct(CodeGen *cg, Type *st, ASTNode *list);

/* Stage 116: emit a string literal's bytes inline as db directives,
 * zero-padded to field_len bytes. Used for char[N] fields/elements. */
static void emit_string_as_bytes(CodeGen *cg, ASTNode *str, int field_len) {
    int byte_len = str->byte_length;
    int j;
    for (j = 0; j < byte_len && j < field_len; j++)
        fprintf(cg->output, "    db %d\n", (unsigned char)str->value[j]);
    while (j < field_len) {
        fprintf(cg->output, "    db 0\n");
        j++;
    }
}

/*
 * Stage 114: emit .data bytes for a global array element recursively.
 * When elem_type is itself an array and the initializer is a brace-list,
 * flatten the nested braces into sequential scalar directive emissions.
 */
static void emit_global_array_elements(CodeGen *cg, Type *arr_type,
                                       ASTNode *list) {
    int length    = arr_type->length;
    Type *elem_type = arr_type->base;
    TypeKind elem_kind = elem_type ? elem_type->kind : TYPE_INT;
    const char *dir = data_init_directive(elem_kind);
    int ninit = list ? list->child_count : 0;
    int cur = 0;
    int j;
    for (j = 0; j < ninit; j++) {
        ASTNode *child = list->children[j];
        ASTNode *elem;
        if (child->type == AST_DESIGNATED_INIT && child->value == NULL) {
            cur = child->byte_length;
            elem = child->children[0];
        } else if (child->type == AST_DESIGNATED_INIT) {
            compile_error("error: member designator in array initializer\n");
            return;
        } else {
            elem = child;
        }
        if (cur >= length) {
            compile_error("error: too many initializers in global array\n");
            return;
        }
        if (elem_type && elem_type->kind == TYPE_ARRAY &&
            elem->type == AST_INITIALIZER_LIST) {
            /* Nested sub-array: recurse. */
            emit_global_array_elements(cg, elem_type, elem);
        } else if (elem_type && elem_type->kind == TYPE_STRUCT &&
                   elem->type == AST_INITIALIZER_LIST) {
            emit_global_struct(cg, elem_type, elem);
        } else if (elem->type == AST_INT_LITERAL) {
            long v = strtol(elem->value, NULL, 10);
            fprintf(cg->output, "    %s %ld\n", dir, v);
        } else if (elem->type == AST_CHAR_LITERAL) {
            long v = (long)(unsigned char)elem->value[0];
            fprintf(cg->output, "    %s %ld\n", dir, v);
        } else if (elem_type && elem_type->kind == TYPE_ARRAY &&
                   elem_type->base && elem_type->base->kind == TYPE_CHAR &&
                   elem->type == AST_STRING_LITERAL) {
            /* Stage 116: char[N] sub-array initialized from string literal. */
            emit_string_as_bytes(cg, elem, elem_type->length);
        } else {
            compile_error("error: unsupported initializer element in "
                          "global array\n");
        }
        cur++;
    }
    /* Zero-fill remaining elements. */
    while (cur < length) {
        if (elem_type && elem_type->kind == TYPE_ARRAY) {
            /* Zero-fill a sub-array by emitting zeros for each element. */
            int sub_total = elem_type->size / (elem_type->base ? elem_type->base->size : 4);
            int b;
            for (b = 0; b < sub_total; b++)
                fprintf(cg->output, "    %s 0\n",
                        data_init_directive(elem_type->base ? elem_type->base->kind : TYPE_INT));
        } else {
            fprintf(cg->output, "    %s 0\n", dir);
        }
        cur++;
    }
}

/*
 * Stage 44: emit .data bytes for a struct value from a brace-list.
 * Recursive: nested struct fields recurse; pointer fields from string
 * literals are added to the pool and emitted as dq Lstr<N>; scalar
 * fields emit the literal value; missing trailing fields emit zero.
 * The label for the whole object has already been emitted by the caller.
 */
/* Maximum struct fields supported for designated global struct init.
 * Matches the largest struct in the compiler's own source. */
#define MAX_STRUCT_FIELDS_DESIGNATED 64

static void emit_global_struct(CodeGen *cg, Type *st, ASTNode *list) {
    int ninit = list ? list->child_count : 0;

    if (st->field_count > MAX_STRUCT_FIELDS_DESIGNATED) {
        compile_error(
            "error: struct has too many fields for designated init "
            "(max %d)\n", MAX_STRUCT_FIELDS_DESIGNATED);
    }

    /* Build a field-index → element map (stage 97: supports designators). */
    ASTNode *slots[MAX_STRUCT_FIELDS_DESIGNATED];
    int si;
    for (si = 0; si < st->field_count; si++) slots[si] = NULL;

    int cur = 0;
    int j;
    for (j = 0; j < ninit; j++) {
        ASTNode *child = list->children[j];
        if (child->type == AST_DESIGNATED_INIT && child->value != NULL) {
            /* Member designator: find field by name. */
            int found = -1;
            int fi;
            for (fi = 0; fi < st->field_count; fi++) {
                if (strcmp(st->fields[fi].name, child->value) == 0) {
                    found = fi;
                    break;
                }
            }
            if (found < 0) {
                compile_error(
                    "error: struct has no member named '%s'\n", child->value);
            }
            slots[found] = child->children[0];
            cur = found + 1;
        } else {
            if (cur >= st->field_count) {
                compile_error("error: too many initializers for struct\n");
            }
            slots[cur] = child;
            cur++;
        }
    }

    /* Emit fields in declared order. */
    int cur_off = 0;
    int i;
    for (i = 0; i < st->field_count; i++) {
        StructField *f = &st->fields[i];
        int fsize = f->full_type ? f->full_type->size : type_kind_bytes(f->kind);
        /* Emit padding bytes to reach the field's declared offset. */
        while (cur_off < f->offset) {
            fprintf(cg->output, "    db 0\n");
            cur_off++;
        }
        ASTNode *elem = slots[i];
        if (elem != NULL) {
            if (f->kind == TYPE_STRUCT && f->full_type &&
                elem->type == AST_INITIALIZER_LIST) {
                emit_global_struct(cg, f->full_type, elem);
            } else if (f->kind == TYPE_POINTER &&
                       elem->type == AST_STRING_LITERAL) {
                int idx = (int)cg->string_pool.len;
                vec_push(&cg->string_pool, &elem);
                fprintf(cg->output, "    dq Lstr%d\n", idx);
            } else if (f->kind == TYPE_ARRAY && f->full_type &&
                       f->full_type->base && f->full_type->base->kind == TYPE_CHAR &&
                       elem->type == AST_STRING_LITERAL) {
                /* Stage 116: char[N] struct field initialized from string literal. */
                emit_string_as_bytes(cg, elem, f->full_type->length);
            } else if (elem->type == AST_INT_LITERAL) {
                long v = strtol(elem->value, NULL, 10);
                fprintf(cg->output, "    %s %ld\n",
                        data_init_directive(f->kind), v);
            } else if (elem->type == AST_CHAR_LITERAL) {
                long v = (long)(unsigned char)elem->value[0];
                fprintf(cg->output, "    %s %ld\n",
                        data_init_directive(f->kind), v);
            } else {
                compile_error(
                    "error: unsupported initializer for struct field '%s'\n",
                    f->name);
            }
        } else {
            /* Zero-fill missing fields. */
            int b;
            for (b = 0; b < fsize; b++)
                fprintf(cg->output, "    db 0\n");
        }
        cur_off = f->offset + fsize;
    }
    /* Emit trailing padding to reach the struct's total size. */
    while (cur_off < st->size) {
        fprintf(cg->output, "    db 0\n");
        cur_off++;
    }
}

/*
 * Stage 22-02: emit section .data for all initialized globals.
 * Emits nothing when no globals are initialized.
 */
static void codegen_emit_data(CodeGen *cg) {
    int has_data = 0;
    for (int i = 0; i < (int)cg->globals.len; i++) {
        GlobalVar *gv_chk = (GlobalVar *)vec_get(&cg->globals, (size_t)i);
        if (gv_chk->is_initialized && !gv_chk->is_extern) { has_data = 1; break; }
    }
    if (!has_data) return;
    fprintf(cg->output, "section .data\n");
    for (int i = 0; i < (int)cg->globals.len; i++) {
        GlobalVar *gv = (GlobalVar *)vec_get(&cg->globals, (size_t)i);
        if (!gv->is_initialized || gv->is_extern) continue;
        if (!gv->is_static_linkage)
            fprintf(cg->output, "global %s%s\n", sp(cg), gv->name);

        if (gv->init_node && gv->kind == TYPE_ARRAY &&
            gv->init_node->type == AST_STRING_LITERAL) {
            /* Stage 43: char s[] = "abc" — emit bytes inline. */
            ASTNode *str = gv->init_node;
            int arr_len = gv->full_type ? gv->full_type->length : str->byte_length + 1;
            fprintf(cg->output, "%s%s: db ", sp(cg), gv->name);
            for (int j = 0; j < arr_len; j++) {
                unsigned char b = (j < str->byte_length)
                                  ? (unsigned char)str->value[j] : 0;
                if (j > 0) fprintf(cg->output, ", ");
                fprintf(cg->output, "%d", b);
            }
            fprintf(cg->output, "\n");
        } else if (gv->init_node &&
                   (gv->kind == TYPE_STRUCT || gv->kind == TYPE_UNION) &&
                   gv->init_node->type == AST_INITIALIZER_LIST) {
            /* Stage 44/72: struct/union global initialized from brace-list. */
            fprintf(cg->output, "%s%s:\n", sp(cg), gv->name);
            if (gv->kind == TYPE_UNION) {
                /* Union: initialize first member, zero-fill the rest. */
                ASTNode *list = gv->init_node;
                int cur_off = 0;
                if (list->child_count > 1) {
                    compile_error( "error: too many initializers for union '%s'\n",
                            gv->name);
                }
                if (list->child_count == 1 && gv->full_type->field_count > 0) {
                    StructField *f = &gv->full_type->fields[0];
                    int fsize = f->full_type ? f->full_type->size : type_kind_bytes(f->kind);
                    ASTNode *elem = list->children[0];
                    if (elem->type == AST_INT_LITERAL) {
                        long v = strtol(elem->value, NULL, 10);
                        fprintf(cg->output, "    %s %ld\n", data_init_directive(f->kind), v);
                    } else if (elem->type == AST_CHAR_LITERAL) {
                        long v = (long)(unsigned char)elem->value[0];
                        fprintf(cg->output, "    %s %ld\n", data_init_directive(f->kind), v);
                    } else {
                        compile_error( "error: unsupported initializer for union '%s'\n",
                                gv->name);
                    }
                    cur_off = fsize;
                }
                while (cur_off < gv->full_type->size) {
                    fprintf(cg->output, "    db 0\n");
                    cur_off++;
                }
            } else {
                emit_global_struct(cg, gv->full_type, gv->init_node);
            }
        } else if (gv->init_node && gv->kind == TYPE_ARRAY &&
                   gv->init_node->type == AST_INITIALIZER_LIST) {
            /* Stage 43/44/97: int values[] = {10,20,30} or struct arrays or
             * designated-index arrays.  Build a slots[] map, then emit. */
            ASTNode *list = gv->init_node;
            int arr_len = gv->full_type ? gv->full_type->length : list->child_count;
            Type *elem_type = gv->full_type ? gv->full_type->base : NULL;
            TypeKind elem_kind = elem_type ? elem_type->kind : TYPE_INT;
            const char *dir = data_init_directive(elem_kind);

/* Maximum array elements supported for designated global array init. */
#define MAX_ARRAY_ELEMS_DESIGNATED 1024
            if (arr_len > MAX_ARRAY_ELEMS_DESIGNATED) {
                compile_error(
                    "error: array too large for designated initializer "
                    "emission\n");
            }
            ASTNode *slots[MAX_ARRAY_ELEMS_DESIGNATED];
            int si;
            for (si = 0; si < arr_len; si++) slots[si] = NULL;

            int cur = 0;
            int jj;
            for (jj = 0; jj < list->child_count; jj++) {
                ASTNode *child = list->children[jj];
                if (child->type == AST_DESIGNATED_INIT &&
                    child->value == NULL) {
                    int idx = child->byte_length;
                    if (idx < 0 || idx >= arr_len) {
                        compile_error(
                            "error: array designator index %d out of "
                            "bounds\n", idx);
                    }
                    cur = idx;
                    slots[cur++] = child->children[0];
                } else if (child->type == AST_DESIGNATED_INIT) {
                    compile_error(
                        "error: member designator in array initializer\n");
                } else {
                    if (cur >= arr_len) {
                        compile_error(
                            "error: too many initializers for array '%s'\n",
                            gv->name);
                    }
                    slots[cur++] = child;
                }
            }

            int j;
            for (j = 0; j < arr_len; j++) {
                if (j == 0) fprintf(cg->output, "%s%s:\n", sp(cg), gv->name);
                ASTNode *elem = slots[j];
                if (elem != NULL) {
                    if (elem_type && elem_type->kind == TYPE_STRUCT &&
                        elem->type == AST_INITIALIZER_LIST) {
                        emit_global_struct(cg, elem_type, elem);
                    } else if (elem_type && elem_type->kind == TYPE_ARRAY &&
                               elem->type == AST_INITIALIZER_LIST) {
                        /* Stage 114: nested brace init for global multidim arrays. */
                        emit_global_array_elements(cg, elem_type, elem);
                    } else if (elem->type == AST_STRING_LITERAL) {
                        if (elem_type && elem_type->kind == TYPE_ARRAY &&
                            elem_type->base && elem_type->base->kind == TYPE_CHAR) {
                            /* Stage 116: char[N] element — emit bytes inline. */
                            emit_string_as_bytes(cg, elem, elem_type->length);
                        } else {
                            /* Pointer or other type — emit address via string pool. */
                            int idx = (int)cg->string_pool.len;
                            vec_push(&cg->string_pool, &elem);
                            fprintf(cg->output, "    dq Lstr%d\n", idx);
                        }
                    } else if (elem->type == AST_INT_LITERAL) {
                        long v = strtol(elem->value, NULL, 10);
                        fprintf(cg->output, "    %s %ld\n", dir, v);
                    } else if (elem->type == AST_CHAR_LITERAL) {
                        long v = (long)(unsigned char)elem->value[0];
                        fprintf(cg->output, "    %s %ld\n", dir, v);
                    } else {
                        compile_error(
                            "error: unsupported initializer element type "
                            "in '%s'\n", gv->name);
                    }
                } else {
                    /* Zero-fill empty slots. */
                    if (elem_type && elem_type->kind == TYPE_STRUCT) {
                        int b;
                        for (b = 0; b < elem_type->size; b++)
                            fprintf(cg->output, "    db 0\n");
                    } else if (elem_type && elem_type->kind == TYPE_ARRAY) {
                        /* Stage 114: zero-fill an empty sub-array slot. */
                        int b;
                        for (b = 0; b < elem_type->size; b++)
                            fprintf(cg->output, "    db 0\n");
                    } else {
                        fprintf(cg->output, "    %s 0\n", dir);
                    }
                }
            }
        } else if (gv->kind == TYPE_POINTER && gv->init_node &&
                   gv->init_node->type == AST_COMPOUND_LITERAL &&
                   gv->init_node->full_type &&
                   gv->init_node->full_type->kind == TYPE_ARRAY) {
            /* Stage 124: array compound literal decaying to pointer.
             * e.g. int *p = (int[]){1,2,3}; emits an anonymous array
             * then a pointer to it. */
            char anon_buf[64];
            snprintf(anon_buf, sizeof(anon_buf), "Lcompound_%d",
                     cg->compound_literal_count++);
            const char *anon = codegen_intern(cg, anon_buf);
            ASTNode *lit = gv->init_node;
            Type *arr_type = lit->full_type;
            int arr_len = arr_type->length;
            Type *elem_type = arr_type->base;
            const char *dir = data_init_directive(elem_type->kind);
            ASTNode *list = (lit->child_count > 0) ? lit->children[0] : NULL;
            int j;
            fprintf(cg->output, "%s:\n", anon);
            for (j = 0; j < arr_len; j++) {
                if (list && j < list->child_count) {
                    ASTNode *e = list->children[j];
                    if (e->type == AST_INT_LITERAL) {
                        long v = strtol(e->value, NULL, 0);
                        fprintf(cg->output, "    %s %ld\n", dir, v);
                    } else if (e->type == AST_CHAR_LITERAL) {
                        long v = (long)(unsigned char)e->value[0];
                        fprintf(cg->output, "    %s %ld\n", dir, v);
                    } else {
                        compile_error(
                            "error: unsupported element in file-scope "
                            "compound literal\n");
                    }
                } else {
                    fprintf(cg->output, "    %s 0\n", dir);
                }
            }
            fprintf(cg->output, "%s%s: dq %s\n", sp(cg), gv->name, anon);
        } else if (gv->kind == TYPE_POINTER && gv->init_node &&
                   gv->init_node->type == AST_ADDR_OF) {
            /* Address-constant initializer: &global or &global[N]. */
            ASTNode *addr = gv->init_node;
            ASTNode *child = (addr->child_count > 0) ? addr->children[0] : NULL;
            if (child && child->type == AST_VAR_REF) {
                fprintf(cg->output, "%s%s: dq %s%s\n", sp(cg), gv->name, sp(cg), child->value);
            } else if (child && child->type == AST_ARRAY_INDEX &&
                       child->child_count == 2 &&
                       child->children[0]->type == AST_VAR_REF &&
                       child->children[1]->type == AST_INT_LITERAL) {
                const char *arr_name = child->children[0]->value;
                long idx = strtol(child->children[1]->value, NULL, 0);
                int elem_sz = (gv->full_type && gv->full_type->base)
                              ? (gv->full_type->base->size > 0
                                 ? gv->full_type->base->size
                                 : type_kind_bytes(gv->full_type->base->kind))
                              : 4;
                if (idx == 0)
                    fprintf(cg->output, "%s%s: dq %s%s\n", sp(cg), gv->name, sp(cg), arr_name);
                else
                    fprintf(cg->output, "%s%s: dq %s%s + %ld\n",
                            sp(cg), gv->name, sp(cg), arr_name, idx * elem_sz);
            } else if (child && child->type == AST_COMPOUND_LITERAL) {
                /* Stage 124: &(type){...} — emit anonymous object, pointer to it. */
                char anon_buf[64];
                snprintf(anon_buf, sizeof(anon_buf), "Lcompound_%d",
                         cg->compound_literal_count++);
                const char *anon = codegen_intern(cg, anon_buf);
                ASTNode *lit = child;
                if (lit->full_type && lit->full_type->kind == TYPE_STRUCT) {
                    fprintf(cg->output, "%s:\n", anon);
                    ASTNode *list = (lit->child_count > 0) ? lit->children[0] : NULL;
                    if (list) emit_global_struct(cg, lit->full_type, list);
                } else {
                    /* Scalar compound literal: &(int){42} or similar. */
                    TypeKind sk = lit->decl_type;
                    ASTNode *val = (lit->child_count > 0) ? lit->children[0] : NULL;
                    long v = (val && val->type == AST_INT_LITERAL)
                             ? strtol(val->value, NULL, 0) : 0;
                    fprintf(cg->output, "%s: %s %ld\n",
                            anon, data_init_directive(sk), v);
                }
                fprintf(cg->output, "%s%s: dq %s\n", sp(cg), gv->name, anon);
            } else {
                compile_error(
                    "error: unsupported address-constant initializer for '%s'\n",
                    gv->name);
            }
        } else if (type_is_fp(gv->kind) && gv->init_label && !gv->is_label_init) {
            /* Stage 109: float/double global initialized from FP literal.
             * Strip trailing f/F suffix before emitting so NASM accepts it. */
            const char *raw = gv->init_label;
            size_t rlen = strlen(raw);
            if (rlen > 0 && (raw[rlen-1] == 'f' || raw[rlen-1] == 'F')) {
                fprintf(cg->output, "%s%s: %s %.*s\n",
                        sp(cg), gv->name, data_init_directive(gv->kind),
                        (int)(rlen-1), raw);
            } else {
                fprintf(cg->output, "%s%s: %s %s\n",
                        sp(cg), gv->name, data_init_directive(gv->kind), raw);
            }
        } else if (gv->is_label_init) {
            /* Stage 25-02 / Stage 43: label-reference initializer. */
            fprintf(cg->output, "%s%s: %s %s%s\n",
                    sp(cg), gv->name, data_init_directive(gv->kind),
                    gv->init_label_is_internal ? "" : sp(cg), gv->init_label);
        } else {
            fprintf(cg->output, "%s%s: %s %ld\n",
                    sp(cg), gv->name, data_init_directive(gv->kind), gv->init_value);
        }
    }
}

static void codegen_emit_bss(CodeGen *cg) {
    int has_bss = 0;
    for (int i = 0; i < (int)cg->globals.len; i++) {
        GlobalVar *gv_chk = (GlobalVar *)vec_get(&cg->globals, (size_t)i);
        if (!gv_chk->is_initialized && !gv_chk->is_extern) { has_bss = 1; break; }
    }
    if (!has_bss) return;

    fprintf(cg->output, "section .bss\n");
    for (int i = 0; i < (int)cg->globals.len; i++) {
        GlobalVar *gv = (GlobalVar *)vec_get(&cg->globals, (size_t)i);
        if (gv->is_initialized || gv->is_extern) continue;
        if (!gv->is_static_linkage)
            fprintf(cg->output, "global %s%s\n", sp(cg), gv->name);
        if (gv->kind == TYPE_ARRAY && gv->full_type) {
            if (gv->full_type->base &&
                gv->full_type->base->kind == TYPE_ARRAY) {
                /* Stage 102: multidimensional — use total byte count. */
                fprintf(cg->output, "%s%s: resb %d\n",
                        sp(cg), gv->name, gv->full_type->size);
            } else {
                /* Stage 116: single-dimension array — always use resb × total byte size. */
                fprintf(cg->output, "%s%s: resb %d\n",
                        sp(cg), gv->name, gv->full_type->size);
            }
        } else if ((gv->kind == TYPE_STRUCT || gv->kind == TYPE_UNION) &&
                   gv->full_type) {
            /* Reserve the exact byte count for struct/union globals. */
            fprintf(cg->output, "%s%s: resb %d\n", sp(cg), gv->name, gv->full_type->size);
        } else {
            fprintf(cg->output, "%s%s: %s 1\n",
                    sp(cg), gv->name, bss_res_directive(gv->kind));
        }
    }
}

/* Stage 71: emit block-scope static variables accumulated during function
 * body emission. Initialized statics go to .data; uninitialized to .bss.
 * These sections are separate from the file-scope globals emitted earlier
 * and are merged by the assembler. */
static void codegen_emit_local_statics(CodeGen *cg) {
    int has_data = 0, has_bss = 0;
    size_t i;
    for (i = 0; i < cg->local_statics.len; i++) {
        LocalStaticVar *sv = (LocalStaticVar *)vec_get(&cg->local_statics, i);
        if (sv->is_initialized) has_data = 1;
        else has_bss = 1;
    }
    if (has_data) {
        fprintf(cg->output, "section .data\n");
        for (i = 0; i < cg->local_statics.len; i++) {
            LocalStaticVar *sv = (LocalStaticVar *)vec_get(&cg->local_statics, i);
            if (!sv->is_initialized) continue;
            /* Stage 101: char array initialized from string literal. */
            if (sv->kind == TYPE_ARRAY && sv->init_node &&
                sv->init_node->type == AST_STRING_LITERAL) {
                ASTNode *str = sv->init_node;
                int arr_len = sv->full_type ? sv->full_type->length
                                            : str->byte_length + 1;
                int j;
                fprintf(cg->output, "%s: db ", sv->label);
                for (j = 0; j < arr_len; j++) {
                    unsigned char b = (j < str->byte_length)
                                      ? (unsigned char)str->value[j] : 0;
                    if (j > 0) fprintf(cg->output, ", ");
                    fprintf(cg->output, "%d", b);
                }
                fprintf(cg->output, "\n");
            /* Stage 101: array initialized from brace-list. */
            } else if (sv->kind == TYPE_ARRAY && sv->init_node &&
                       sv->init_node->type == AST_INITIALIZER_LIST) {
                ASTNode *list = sv->init_node;
                int arr_len = sv->full_type ? sv->full_type->length
                                            : list->child_count;
                Type *elem_type = sv->full_type ? sv->full_type->base : NULL;
                TypeKind elem_kind = elem_type ? elem_type->kind : TYPE_INT;
                const char *dir = data_init_directive(elem_kind);
                if (arr_len > MAX_ARRAY_ELEMS_DESIGNATED) {
                    compile_error(
                        "error: array too large for designated initializer "
                        "emission\n");
                }
                ASTNode *slots[MAX_ARRAY_ELEMS_DESIGNATED];
                int si;
                for (si = 0; si < arr_len; si++) slots[si] = NULL;
                int cur = 0;
                int jj;
                for (jj = 0; jj < list->child_count; jj++) {
                    ASTNode *child = list->children[jj];
                    if (child->type == AST_DESIGNATED_INIT &&
                        child->value == NULL) {
                        /* Index designator: [N] = value */
                        int idx = child->byte_length;
                        if (idx < 0 || idx >= arr_len) {
                            compile_error(
                                "error: array designator index %d out of "
                                "bounds\n", idx);
                        }
                        cur = idx;
                        slots[cur++] = child->children[0];
                    } else if (child->type == AST_DESIGNATED_INIT) {
                        /* Member designator in array context */
                        compile_error(
                            "error: member designator in array initializer\n");
                    } else {
                        if (cur >= arr_len) {
                            compile_error(
                                "error: too many initializers for static "
                                "array\n");
                        }
                        slots[cur++] = child;
                    }
                }
                int j;
                for (j = 0; j < arr_len; j++) {
                    if (j == 0) fprintf(cg->output, "%s:\n", sv->label);
                    ASTNode *elem = slots[j];
                    if (elem != NULL) {
                        if (elem_type && elem_type->kind == TYPE_STRUCT &&
                            elem->type == AST_INITIALIZER_LIST) {
                            /* Stage 102: struct element in static array. */
                            emit_global_struct(cg, elem_type, elem);
                        } else if (elem_type && elem_type->kind == TYPE_UNION &&
                                   elem->type == AST_INITIALIZER_LIST) {
                            /* Stage 102: union element — first-member init. */
                            int cur_off = 0;
                            if (elem->child_count > 1) {
                                compile_error(
                                    "error: too many initializers for union "
                                    "element\n");
                            }
                            if (elem->child_count == 1 &&
                                elem_type->field_count > 0) {
                                StructField *f = &elem_type->fields[0];
                                int fsize = f->full_type
                                            ? f->full_type->size
                                            : type_kind_bytes(f->kind);
                                ASTNode *uelem = elem->children[0];
                                if (uelem->type == AST_INT_LITERAL) {
                                    long v = strtol(uelem->value, NULL, 10);
                                    fprintf(cg->output, "    %s %ld\n",
                                            data_init_directive(f->kind), v);
                                } else if (uelem->type == AST_CHAR_LITERAL) {
                                    long v = (long)(unsigned char)uelem->value[0];
                                    fprintf(cg->output, "    %s %ld\n",
                                            data_init_directive(f->kind), v);
                                } else {
                                    compile_error(
                                        "error: unsupported initializer for "
                                        "union element\n");
                                }
                                cur_off = fsize;
                            }
                            while (cur_off < elem_type->size) {
                                fprintf(cg->output, "    db 0\n");
                                cur_off++;
                            }
                        } else if (elem_type && elem_type->kind == TYPE_ARRAY &&
                                   elem->type == AST_INITIALIZER_LIST) {
                            /* Stage 102: inner dimension row of a 2D array. */
                            Type *scalar_type = elem_type->base;
                            if (scalar_type == NULL ||
                                scalar_type->kind == TYPE_ARRAY) {
                                compile_error(
                                    "error: initialized static arrays deeper "
                                    "than 2D are not yet supported\n");
                            }
                            {
                                const char *row_dir =
                                    data_init_directive(scalar_type->kind);
                                int row_len = elem_type->length;
                                int provided = elem->child_count;
                                int ri;
                                for (ri = 0; ri < row_len; ri++) {
                                    if (ri < provided) {
                                        ASTNode *re = elem->children[ri];
                                        if (re->type == AST_INT_LITERAL) {
                                            long v = strtol(re->value,
                                                            NULL, 10);
                                            fprintf(cg->output,
                                                    "    %s %ld\n",
                                                    row_dir, v);
                                        } else if (re->type ==
                                                   AST_CHAR_LITERAL) {
                                            long v = (long)(unsigned char)
                                                     re->value[0];
                                            fprintf(cg->output,
                                                    "    %s %ld\n",
                                                    row_dir, v);
                                        } else {
                                            compile_error(
                                                "error: unsupported element "
                                                "in 2D static array "
                                                "initializer\n");
                                        }
                                    } else {
                                        fprintf(cg->output, "    %s 0\n",
                                                row_dir);
                                    }
                                }
                            }
                        } else if (elem->type == AST_INT_LITERAL) {
                            long v = strtol(elem->value, NULL, 10);
                            fprintf(cg->output, "    %s %ld\n", dir, v);
                        } else if (elem->type == AST_CHAR_LITERAL) {
                            long v = (long)(unsigned char)elem->value[0];
                            fprintf(cg->output, "    %s %ld\n", dir, v);
                        } else {
                            compile_error(
                                "error: unsupported initializer element in "
                                "block-scope static array\n");
                        }
                    } else {
                        /* Zero-fill missing slots. */
                        if (elem_type && (elem_type->kind == TYPE_STRUCT ||
                                          elem_type->kind == TYPE_UNION ||
                                          elem_type->kind == TYPE_ARRAY)) {
                            int b;
                            for (b = 0; b < elem_type->size; b++)
                                fprintf(cg->output, "    db 0\n");
                        } else {
                            fprintf(cg->output, "    %s 0\n", dir);
                        }
                    }
                }
            /* Stage 101: struct initialized from brace-list. */
            } else if (sv->kind == TYPE_STRUCT && sv->init_node) {
                fprintf(cg->output, "%s:\n", sv->label);
                emit_global_struct(cg, sv->full_type, sv->init_node);
            /* Stage 101: union initialized from brace-list. */
            } else if (sv->kind == TYPE_UNION && sv->init_node) {
                fprintf(cg->output, "%s:\n", sv->label);
                {
                    ASTNode *list = sv->init_node;
                    int cur_off = 0;
                    if (list->child_count > 1) {
                        compile_error(
                            "error: too many initializers for static union\n");
                    }
                    if (list->child_count == 1 &&
                        sv->full_type->field_count > 0) {
                        StructField *f = &sv->full_type->fields[0];
                        int fsize = f->full_type ? f->full_type->size
                                                 : type_kind_bytes(f->kind);
                        ASTNode *elem = list->children[0];
                        if (elem->type == AST_INT_LITERAL) {
                            long v = strtol(elem->value, NULL, 10);
                            fprintf(cg->output, "    %s %ld\n",
                                    data_init_directive(f->kind), v);
                        } else if (elem->type == AST_CHAR_LITERAL) {
                            long v = (long)(unsigned char)elem->value[0];
                            fprintf(cg->output, "    %s %ld\n",
                                    data_init_directive(f->kind), v);
                        } else {
                            compile_error(
                                "error: unsupported initializer for static "
                                "union\n");
                        }
                        cur_off = fsize;
                    }
                    while (cur_off < sv->full_type->size) {
                        fprintf(cg->output, "    db 0\n");
                        cur_off++;
                    }
                }
            } else if (sv->is_label_init && sv->init_node &&
                       sv->init_node->type == AST_VAR_REF) {
                /* Static pointer initialized from function designator. */
                fprintf(cg->output, "%s: dq %s%s\n", sv->label, sp(cg), sv->init_node->value);
            } else if (sv->is_label_init && sv->init_node &&
                       sv->init_node->type == AST_ADDR_OF &&
                       sv->init_node->child_count == 1) {
                /* Static pointer initialized from address constant. */
                ASTNode *child = sv->init_node->children[0];
                if (child->type == AST_VAR_REF) {
                    fprintf(cg->output, "%s: dq %s%s\n", sv->label, sp(cg), child->value);
                } else if (child->type == AST_ARRAY_INDEX &&
                           child->child_count == 2 &&
                           child->children[0]->type == AST_VAR_REF &&
                           child->children[1]->type == AST_INT_LITERAL) {
                    const char *arr_name = child->children[0]->value;
                    long idx = strtol(child->children[1]->value, NULL, 0);
                    int elem_sz = (sv->full_type && sv->full_type->base)
                                  ? (sv->full_type->base->size > 0
                                     ? sv->full_type->base->size
                                     : type_kind_bytes(sv->full_type->base->kind))
                                  : 4;
                    if (idx == 0)
                        fprintf(cg->output, "%s: dq %s%s\n", sv->label, sp(cg), arr_name);
                    else
                        fprintf(cg->output, "%s: dq %s%s + %ld\n",
                                sv->label, sp(cg), arr_name, idx * elem_sz);
                } else {
                    compile_error(
                        "error: unsupported address-constant initializer for "
                        "block-scope static\n");
                }
            } else {
                /* Scalar fallthrough. */
                fprintf(cg->output, "%s: %s %ld\n",
                        sv->label, data_init_directive(sv->kind), sv->init_value);
            }
        }
    }
    if (has_bss) {
        fprintf(cg->output, "section .bss\n");
        for (i = 0; i < cg->local_statics.len; i++) {
            LocalStaticVar *sv = (LocalStaticVar *)vec_get(&cg->local_statics, i);
            if (sv->is_initialized) continue;
            /* Stage 101/102: array/struct/union bss. */
            if (sv->kind == TYPE_ARRAY && sv->full_type) {
                if (sv->full_type->base &&
                    sv->full_type->base->kind == TYPE_ARRAY) {
                    /* Stage 102: multidimensional — use total byte count. */
                    fprintf(cg->output, "%s: resb %d\n",
                            sv->label, sv->full_type->size);
                } else {
                    /* Stage 116: single-dimension array — always use resb × total byte size. */
                    fprintf(cg->output, "%s: resb %d\n",
                            sv->label, sv->full_type->size);
                }
            } else if ((sv->kind == TYPE_STRUCT || sv->kind == TYPE_UNION) &&
                       sv->full_type) {
                fprintf(cg->output, "%s: resb %d\n", sv->label, sv->full_type->size);
            } else {
                fprintf(cg->output, "%s: %s 1\n",
                        sv->label, bss_res_directive(sv->kind));
            }
        }
    }
}

void codegen_translation_unit(CodeGen *cg, ASTNode *node) {
    cg->tu_root = node;
    if (node->type == AST_TRANSLATION_UNIT) {
        /* Stage 22-01/22-02: first pass — register all file-scope globals.
         * AST_DECL_LIST (from comma-separated declarations) is expanded
         * so each individual AST_DECLARATION is registered in turn.
         * Stage 23: extern-only declarations (no definition in this TU)
         * are skipped — they allocate no storage. */
        for (int i = 0; i < node->child_count; i++) {
            ASTNode *child = node->children[i];
            if (child->type == AST_DECLARATION) {
                codegen_add_global(cg, child);
            } else if (child->type == AST_DECL_LIST) {
                for (int j = 0; j < child->child_count; j++) {
                    codegen_add_global(cg, child->children[j]);
                }
            }
        }
        codegen_emit_data(cg);
        codegen_emit_bss(cg);
    }
    fprintf(cg->output, "section .text\n");
    if (node->type == AST_TRANSLATION_UNIT) {
        codegen_emit_externs(cg, node);
        for (int i = 0; i < node->child_count; i++) {
            codegen_function(cg, node->children[i]);
        }
    }
    codegen_emit_string_pool(cg);
    codegen_emit_fp_literals(cg);
    /* Stage 71: emit block-scope static variable storage accumulated
     * during function body emission. */
    codegen_emit_local_statics(cg);
    /* Mark the stack as non-executable so the linker doesn't warn about a
     * missing .note.GNU-stack section (ELF ABI requirement on Linux).
     * Stage 179: ELF-only marker — omitted for Mach-O output. */
    if (!cg->target_macho)
        fprintf(cg->output, "\nsection .note.GNU-stack noalloc noexec nowrite progbits\n");
}
