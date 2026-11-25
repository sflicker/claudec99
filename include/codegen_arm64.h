#ifndef CCOMPILER_CODEGEN_ARM64_H
#define CCOMPILER_CODEGEN_ARM64_H

#include <stdio.h>
#include "ast.h"
#include "vec.h"

/* Stage 181: ARM64 (AArch64) Apple/GNU-syntax code generator for the
 * arm64-macos target.  Phase 1 skeleton — see docs/outlines/
 * arm64-macos-backend-roadmap.md for the phased plan.
 *
 * Stage 182 (Phase 2): signed int/long locals and straight-line integer
 * arithmetic.  Locals live in frame slots addressed from x29.
 *
 * Stage 184 (Phase 4): int/long parameters and direct calls.
 *
 * Stage 185 (Phase 5): file-scope objects and block-scope statics. */

/* Stage 182: one block-scope local variable.  Stage 185: also used for
 * file-scope objects and block-scope statics, which live at a symbol. */
typedef struct {
    const char *name;
    int offset;        /* slot is at [x29, #-offset] */
    int is_long;       /* 1 = 64-bit (long / long long), 0 = 32-bit int */
    int scope_depth;   /* block nesting depth that declared it */
    const char *symbol; /* Stage 185: NULL for a frame slot, else _x / _f.x.<n> */
    int via_got;       /* Stage 185: extern-only object, reached via the GOT */
} Arm64Local;

/* Stage 185: one object with static storage to emit after the functions. */
typedef struct {
    const char *symbol;
    int is_long;
    int is_global;           /* emit .globl */
    int is_initialized;      /* 1 = __DATA,__data, 0 = .zerofill */
    long value;
} Arm64Static;

/* Stage 183: one break/continue target.  Loops push {n, n}; a switch
 * pushes {n, -1} (continue passes through it to the enclosing loop). */
typedef struct {
    int break_label;
    int continue_label;
} Arm64Jump;

/* Stage 183: one case/default label of a switch. */
typedef struct {
    ASTNode *node;
    int label;
} Arm64SwitchLabel;

/* Stage 183: per-switch label table. */
typedef struct {
    Vec entries;             /* Arm64SwitchLabel, in source order */
    int default_label;       /* -1 when there is no default */
} Arm64Switch;

typedef struct {
    FILE *output;
    /* Stage 182: per-function state. */
    Vec locals;              /* Arm64Local, innermost scope last */
    int scope_depth;         /* current block nesting depth */
    int next_offset;         /* bytes of frame handed out so far */
    int frame_size;          /* local area size, multiple of 16 */
    const char *func_name;   /* current function (for the epilogue label) */
    int ret_is_long;         /* current function returns a 64-bit value */
    /* Stage 183: control flow. */
    int label_count;         /* translation-unit-wide internal label counter */
    Vec jumps;               /* Arm64Jump, innermost last */
    Vec switches;            /* Arm64Switch, innermost last */
    Vec user_labels;         /* const char *, labels of the current function */
    /* Stage 184: functions and calls. */
    ASTNode *tu;             /* translation unit, for function lookup */
    /* Stage 185: static storage. */
    Vec globals;             /* Arm64Local, one per file-scope object */
    Vec statics;             /* Arm64Static, in emission order */
} CodeGenArm64;

void codegen_arm64_init(CodeGenArm64 *cg, FILE *output);
void codegen_arm64_translation_unit(CodeGenArm64 *cg, ASTNode *tu);
void codegen_arm64_free(CodeGenArm64 *cg);

#endif
