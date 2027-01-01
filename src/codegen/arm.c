/*
 * arm.c - ARM64 code generator (AAPCS64).
 *
 * Integer results live in w0; double results live in d0. x29 is the frame
 * pointer and x30 is the link register.
 *
 * Part of the Drift compiler, split out of the original monolithic drift.c.
 * See drift.h for the shared declarations.
 *
 * --- Changes for while/for loops ---
 *
 * generate_arm_statement() now handles NODE_WHILE and NODE_FOR:
 *
 *   while:
 *     .Lstart:
 *       <condition>          ; cmp w0, #0
 *       b.eq    .Lend
 *       <body>
 *       b       .Lstart
 *     .Lend:
 *
 *   for:
 *     <initializer>          ; emitted once before the loop
 *     .Lstart:
 *       <condition>          ; cmp w0, #0
 *       b.eq    .Lend
 *       <body>
 *       <update>             ; i = i + 1
 *       b       .Lstart
 *     .Lend:
 */

#include "../core/drift.h"
#include <string.h>

/* The return type of the function currently being emitted. */
static Type current_return_type;

/* Forward declarations (mutually recursive expression/statement). */
static void generate_arm_expression(struct ASTNode *node, Type wanted);
static void generate_arm_statement(struct ASTNode *node);

/* Current break/continue targets for nested loop statements. */
static int break_label;
static int continue_label;
static int in_loop;

/* Integer results live in w0; float results live in s0/d0. */
static void emit_arm_convert(Type from, Type to) {
    /* C enums are int-compatible for arithmetic and conversions. */
    if (from == TYPE_ENUM) {
        from = TYPE_I32;
    }
    if (to == TYPE_ENUM) {
        to = TYPE_I32;
    }
    if (from == to) {
        return;
    }

    if (from == TYPE_F32 && to == TYPE_F64) {
        emit("    fcvt    d0, s0");
    }
	else if (from == TYPE_F64 && to == TYPE_F32) {
        emit("    fcvt    s0, d0");
    }
	else if (is_float_type(from)) {
        if (from == TYPE_F32) {
            if (to == TYPE_I64) {
                emit("    fcvtzs  x0, s0");
            } else {
                emit("    fcvtzs  w0, s0");
            }
        }
		else {
            if (to == TYPE_I64) {
                emit("    fcvtzs  x0, d0");
            } else {
                emit("    fcvtzs  w0, d0");
            }
        }
    }
	else if (is_float_type(to)) {
        if (to == TYPE_F32) {
            if (from == TYPE_I64) {
                emit("    scvtf   s0, x0");
            } else {
                emit("    scvtf   s0, w0");
            }
        }
		else {
            if (from == TYPE_I64) {
                emit("    scvtf   d0, x0");
            } else {
                emit("    scvtf   d0, w0");
            }
        }
    }
}

/* Load a local into w0 (or s0/d0 for floats), sign-extending narrow types. */
static void emit_arm_load_local(struct Local *local, Type wanted) {
    if (local->pointer_depth > 0) {
        emit("    ldr     x0, [x29, #-%d]", local->offset);
        return;
    }
    switch (local->type) {
    case TYPE_F64:
        emit("    ldr     d0, [x29, #-%d]", local->offset);
        break;
    case TYPE_F32:
        emit("    ldr     s0, [x29, #-%d]", local->offset);
        break;
    case TYPE_I16:
        emit("    ldrsh   w0, [x29, #-%d]", local->offset);
        break;
    case TYPE_UI16:
        emit("    ldrh    w0, [x29, #-%d]", local->offset);
        break;
    case TYPE_I8: // falls though to char
    case TYPE_CHAR:
        emit("    ldrsb   w0, [x29, #-%d]", local->offset);
        break;
    case TYPE_UI8:
        emit("    ldrb    w0, [x29, #-%d]", local->offset);
        break;
    case TYPE_STR:
        emit("    ldr     x0, [x29, #-%d]", local->offset);
        break;
    case TYPE_I64:
        emit("    ldr     x0, [x29, #-%d]", local->offset);
        break;
    default:
        emit("    ldr     w0, [x29, #-%d]", local->offset);
        break;
    }

    emit_arm_convert(local->type, wanted);
}

/* Store the low bits of w0/s0/d0 according to the variable's type. */
static void emit_arm_store_local(struct Local *local) {
    if (local->pointer_depth > 0) {
        emit("    str     x0, [x29, #-%d]", local->offset);
        return;
    }
    switch (local->type) {
    case TYPE_F64:
        emit("    str     d0, [x29, #-%d]", local->offset);
        break;
    case TYPE_F32:
        emit("    str     s0, [x29, #-%d]", local->offset);
        break;
    case TYPE_I16:
        emit("    strh    w0, [x29, #-%d]", local->offset);
        break;
    case TYPE_UI16:
        emit("    strh    w0, [x29, #-%d]", local->offset);
        break;
    case TYPE_CHAR:
        emit("    strb    w0, [x29, #-%d]", local->offset);
        break;
    case TYPE_UI8:
        emit("    strb    w0, [x29, #-%d]", local->offset);
        break;
    case TYPE_STR:
        emit("    str     x0, [x29, #-%d]", local->offset);
        break;
    case TYPE_I64:
        emit("    str     x0, [x29, #-%d]", local->offset);
        break;
    default:
        emit("    str     w0, [x29, #-%d]", local->offset);
        break;
    }
}

/*
 * ARM64 float comparisons. Two extra comparisons detect NaN operands so
 * that `x == x` is false and `x != x` is true, matching the x86 backend.
 */
static void emit_arm_float_compare(DriftTokenType op, Type float_type) {
    if (float_type == TYPE_F32) {
        emit("    fcmp    s0, s0");
        emit("    cset    w2, eq");
        emit("    fcmp    s1, s1");
        emit("    cset    w3, eq");
        emit("    and     w2, w2, w3"); /* 1 when neither operand is NaN */
        emit("    fcmp    s0, s1");
    }
	else {
        emit("    fcmp    d0, d0");
        emit("    cset    w2, eq");
        emit("    fcmp    d1, d1");
        emit("    cset    w3, eq");
        emit("    and     w2, w2, w3"); /* 1 when neither operand is NaN */
        emit("    fcmp    d0, d1");
    }

    switch (op) {
    case TOK_LT:
        emit("    cset    w0, mi");
        break;
    case TOK_GT:
        emit("    cset    w0, gt");
        break;
    case TOK_EQ:
        emit("    cset    w0, eq");
        emit("    and     w0, w0, w2");
        break;
    case TOK_NEQ:
        emit("    cset    w0, ne");
        emit("    eor     w3, w2, #1");
        emit("    orr     w0, w0, w3");
        break;
    default:
        error("unknown comparison operator");
    }
}

/* Materialise a 32-bit unsigned immediate in a 64-bit register. */
static void emit_arm_load_imm(const char *reg, unsigned int value) {
    emit("    movz    %s, #%u", reg, value & 0xFFFFu);
    if (value >> 16) {
        emit("    movk    %s, #%u, lsl #16", reg, (value >> 16) & 0xFFFFu);
    }
}

/*
 * Compute the address of array[index] into x9 (or another register when
 * requested). Constant indices are folded into the frame offset; dynamic
 * indices are scaled by the packed element size at runtime.
 */
static struct Local *emit_arm_element_address(const char *name,
                                              struct ASTNode *index,
                                              int line, const char *addr_reg,
                                              int *const_index_out) {
    struct Local *local = resolve_array_index(name, index, line, const_index_out);

    if (*const_index_out >= 0) {
        int addr_offset = local->offset -
                          (*const_index_out) * local->element_size;
        emit_arm_load_imm("x11", (unsigned int)addr_offset);
        emit("    sub     x9, x29, x11");
    }
    else {
        generate_arm_expression(index, TYPE_I32);
        emit("    sxtw    x10, w0");
        emit_arm_load_imm("x11", (unsigned int)local->element_size);
        emit("    mul     x10, x10, x11");
        emit_arm_load_imm("x11", (unsigned int)local->offset);
        emit("    sub     x9, x29, x11");
        emit("    add     x9, x9, x10");
    }
    if (strcmp(addr_reg, "x9") != 0) {
        emit("    mov     %s, x9", addr_reg);
    }
    return local;
}

/* Load one array element from [x9] into w0/x0 or s0/d0. */
static void emit_arm_load_element(Type type, int pointer_depth) {
    if (pointer_depth > 0) {
        emit("    ldr     x0, [x9]");
        return;
    }
    switch (type) {
    case TYPE_F64:
        emit("    ldr     d0, [x9]");
        break;
    case TYPE_F32:
        emit("    ldr     s0, [x9]");
        break;
    case TYPE_I16:
        emit("    ldrsh   w0, [x9]");
        break;
    case TYPE_UI16:
        emit("    ldrh    w0, [x9]");
        break;
    case TYPE_I8:
    case TYPE_CHAR:
        emit("    ldrsb   w0, [x9]");
        break;
    case TYPE_UI8:
    case TYPE_BOOL:
        emit("    ldrb    w0, [x9]");
        break;
    case TYPE_I64:
    case TYPE_STR:
        emit("    ldr     x0, [x9]");
        break;
    default:
        emit("    ldr     w0, [x9]");
        break;
    }
}

/* Store one array element from w0/x0 or s0/d0 into [x9]. */
static void emit_arm_store_element(Type type, int pointer_depth) {
    if (pointer_depth > 0) {
        emit("    str     x0, [x9]");
        return;
    }
    switch (type) {
    case TYPE_F64:
        emit("    str     d0, [x9]");
        break;
    case TYPE_F32:
        emit("    str     s0, [x9]");
        break;
    case TYPE_I8:
    case TYPE_UI8:
    case TYPE_CHAR:
    case TYPE_BOOL:
        emit("    strb    w0, [x9]");
        break;
    case TYPE_I16:
    case TYPE_UI16:
        emit("    strh    w0, [x9]");
        break;
    case TYPE_I64:
    case TYPE_STR:
        emit("    str     x0, [x9]");
        break;
    default:
        emit("    str     w0, [x9]");
        break;
    }
}

/* Zero-initialise the whole array (omitted initializers stay zero). */
static void emit_arm_zero_array(struct Local *local) {
    int label_start = new_label();
    int label_end = new_label();
    int size = local->array_length * local->element_size;

    emit_arm_load_imm("x11", (unsigned int)local->offset);
    emit("    sub     x9, x29, x11");
    emit("    mov     x10, #0");
    emit_arm_load_imm("x11", (unsigned int)size);
    emit(".L%d:", label_start);
    emit("    cmp     x10, x11");
    emit("    b.hs    .L%d", label_end);
    emit("    strb    wzr, [x9, x10]");
    emit("    add     x10, x10, #1");
    emit("    b       .L%d", label_start);
    emit(".L%d:", label_end);
}

static void emit_arm_array_initializer(struct Local *local,
                                       struct ASTNode *init) {
    int i;
    emit_arm_zero_array(local);
    for (i = 0; i < init->array_init.count; i++) {
        int addr_offset = local->offset - i * local->element_size;
        int is_float = local->pointer_depth == 0 && is_float_type(local->type);

        generate_arm_expression(init->array_init.elements[i], local->type);
        if (is_float) {
            if (local->type == TYPE_F32) {
                emit("    str     s0, [sp, #-16]!");
            }
            else {
                emit("    str     d0, [sp, #-16]!");
            }
        }
        else {
            emit("    str     x0, [sp, #-16]!");
        }
        emit_arm_load_imm("x11", (unsigned int)addr_offset);
        emit("    sub     x9, x29, x11");
        if (is_float) {
            if (local->type == TYPE_F32) {
                emit("    ldr     s0, [sp], #16");
            }
            else {
                emit("    ldr     d0, [sp], #16");
            }
        }
        else {
            emit("    ldr     x0, [sp], #16");
        }
        emit_arm_store_element(local->type, local->pointer_depth);
    }
}

/* Materialise an integer constant (literal or enumerator) and convert. */
static void emit_arm_int_constant(int value, Type wanted) {
    if (wanted == TYPE_I64) {
        uint64_t uval = (uint64_t)value;
        emit("    movz    x0, #%u", (unsigned)(uval & 0xFFFFu));
        if ((uval >> 16) & 0xFFFFu) {
            emit("    movk    x0, #%u, lsl #16",
                 (unsigned)((uval >> 16) & 0xFFFFu));
        }
        if ((uval >> 32) & 0xFFFFu) {
            emit("    movk    x0, #%u, lsl #32",
                 (unsigned)((uval >> 32) & 0xFFFFu));
        }
        if ((uval >> 48) & 0xFFFFu) {
            emit("    movk    x0, #%u, lsl #48",
                 (unsigned)((uval >> 48) & 0xFFFFu));
        }
    } else if (value >= 0 && value <= 65535) {
        emit("    mov     w0, #%d", value);
    }
	else {
        emit("    mov     w0, #%d", value & 0xFFFF);
        if (value >> 16) {
            emit("    movk    w0, #%d, lsl #16",
                 (value >> 16) & 0xFFFF);
        }
    }
    emit_arm_convert(TYPE_I32, wanted);
}

/*
 * ARM64 version of the expression generator. Integer results are left in
 * w0, double results in d0. The tree walk mirrors the x86-64 backend.
 */
static void generate_arm_expression(struct ASTNode *node, Type wanted) {
    switch (node->type) {
    case NODE_NUMBER:
        emit_arm_int_constant(node->number.value, wanted);
        break;

    case NODE_NULL:
        /* null pointer value: a zero address */
        emit("    movz    x0, #0");
        break;

    case NODE_STRING: {
        int index = node->string.index;
        const char *label = string_label(index);
        if (target_is_macos) {
            /*
             * Mach-O uses page-relative relocations for AArch64 symbol
             * addresses; `adr x0, label` has no valid Mach-O fixup kind.
             */
            emit("    adrp    x0, %s@PAGE", label);
            emit("    add     x0, x0, %s@PAGEOFF", label);
        }
        else {
            emit("    adr     x0, %s", label);
        }
        break;
    }

    case NODE_FNUMBER: {
        /*
         * Materialise the IEEE-754 bit pattern in an integer register and
         * move it to the FP register. This avoids a PC-relative literal
         * load, whose relocation syntax differs between ELF, Mach-O, and
         * COFF. The same instruction sequence therefore assembles for every
         * AArch64 target.
         */
        if (node->float_number.is_f32) {
            float value = (float)node->float_number.value;
            uint32_t bits;
            memcpy(&bits, &value, sizeof(bits));
            emit("    movz    w0, #%u", (unsigned)(bits & 0xFFFFu));
            emit("    movk    w0, #%u, lsl #16",
                 (unsigned)((bits >> 16) & 0xFFFFu));
            emit("    fmov    s0, w0");
            emit_arm_convert(TYPE_F32, wanted);
        }
		else {
            uint64_t bits;
            memcpy(&bits, &node->float_number.value, sizeof(bits));
            emit("    movz    x0, #%u", (unsigned)(bits & 0xFFFFu));
            emit("    movk    x0, #%u, lsl #16",
                 (unsigned)((bits >> 16) & 0xFFFFu));
            emit("    movk    x0, #%u, lsl #32",
                 (unsigned)((bits >> 32) & 0xFFFFu));
            emit("    movk    x0, #%u, lsl #48",
                 (unsigned)((bits >> 48) & 0xFFFFu));
            emit("    fmov    d0, x0");
            emit_arm_convert(TYPE_F64, wanted);
        }
        break;
    }
    case NODE_IDENTIFIER: {
        struct Local *local = find_local(node->identifier.name);
        int enum_value;
        if (!local) {
            if (find_enum_constant(node->identifier.name, &enum_value)) {
                emit_arm_int_constant(enum_value, wanted);
                break;
            }
            error_at(node->line, "undefined variable '%s'",
                     node->identifier.name);
        }
        emit_arm_load_local(local, wanted);
        break;
    }

    case NODE_STRUCT_ACCESS: {
        /* expr.field: compute address of field within struct local, then load. */
        struct ASTNode *obj = node->struct_access.object;
        struct Local *local = NULL;
        int field_i;
        int field_offset = 0;
        Type field_type = TYPE_I32;
        int addr_offset;

        if (!obj || obj->type != NODE_IDENTIFIER) {
            error_at(node->line, "struct field access requires a variable");
        }
        local = find_local(obj->identifier.name);
        if (!local) {
            error_at(node->line, "undefined variable '%s'", obj->identifier.name);
        }
        if (local->type != TYPE_STRUCT || local->struct_index < 0) {
            error_at(node->line, "variable '%s' is not a struct",
                     obj->identifier.name);
        }

        for (field_i = 0; field_i < struct_defs[local->struct_index].field_count;
             field_i++) {
            if (strcmp(struct_defs[local->struct_index].fields[field_i].name,
                       node->struct_access.field) == 0) {
                field_offset = struct_defs[local->struct_index].fields[field_i].offset;
                field_type = struct_defs[local->struct_index].fields[field_i].type;
                break;
            }
        }
        if (field_i >= struct_defs[local->struct_index].field_count) {
            error_at(node->line,
                     "struct '%s' has no field '%s'",
                     struct_defs[local->struct_index].name, node->struct_access.field);
        }

        /* Field address = [x29 - local->offset + field_offset]
         *               = [x29 - (local->offset - field_offset)] */
        addr_offset = local->offset - field_offset;

        switch (field_type) {
        case TYPE_F64:
            emit("    ldr     d0, [x29, #-%d]", addr_offset);
            break;
        case TYPE_F32:
            emit("    ldr     s0, [x29, #-%d]", addr_offset);
            break;
        case TYPE_I16:
            emit("    ldrsh   w0, [x29, #-%d]", addr_offset);
            break;
        case TYPE_UI16:
            emit("    ldrh    w0, [x29, #-%d]", addr_offset);
            break;
        case TYPE_I8:
        case TYPE_CHAR:
            emit("    ldrsb   w0, [x29, #-%d]", addr_offset);
            break;
        case TYPE_UI8:
            emit("    ldrb    w0, [x29, #-%d]", addr_offset);
            break;
        case TYPE_STR:
            emit("    ldr     x0, [x29, #-%d]", addr_offset);
            break;
        default:
            emit("    ldr     w0, [x29, #-%d]", addr_offset);
            break;
        }

        emit_arm_convert(field_type, wanted);
        break;
    }

    case NODE_NAMESPACE_ACCESS: {
        struct Local *local = find_local(node->namespace_access.name);
        if (!local) {
            error_at(node->line, "undefined variable '%s'",
                     node->namespace_access.name);
        }
        emit_arm_load_local(local, wanted);
        break;
    }

    case NODE_INDEX: {
        struct ASTNode *base = node->index.base;
        int const_index;
        struct Local *local;
        if (!base || base->type != NODE_IDENTIFIER) {
            error_at(node->line, "array subscript requires a variable");
        }
        local = emit_arm_element_address(base->identifier.name,
                                         node->index.index, node->line,
                                         "x9", &const_index);
        emit_arm_load_element(local->type, local->pointer_depth);
        if (local->pointer_depth == 0) {
            emit_arm_convert(local->type, wanted);
        }
        break;
    }

    case NODE_ADDR: {
        if (node->unary.operand->type == NODE_IDENTIFIER) {
            struct Local *local = find_local(node->unary.operand->identifier.name);
            if (!local) {
                error_at(node->line, "undefined variable '%s'",
                         node->unary.operand->identifier.name);
            }
            emit_arm_load_imm("x10", (unsigned int)local->offset);
            emit("    sub     x0, x29, x10");
        } else if (node->unary.operand->type == NODE_INDEX) {
            struct ASTNode *index_node = node->unary.operand;
            struct ASTNode *base = index_node->index.base;
            int const_index;
            if (!base || base->type != NODE_IDENTIFIER) {
                error_at(node->line, "array subscript requires a variable");
            }
            emit_arm_element_address(base->identifier.name,
                                     index_node->index.index, node->line,
                                     "x0", &const_index);
        } else {
            error_at(node->line, "address-of requires a local variable");
        }
        break;
    }

    case NODE_BINARY: {
        Type operand_type = binary_operand_type(node);
        int operands_are_float = is_float_type(operand_type);
        int operands_are_i64 = (operand_type == TYPE_I64);
        Type result_type;

        generate_arm_expression(node->binary.left, operand_type);
        if (operand_type == TYPE_F32) {
            emit("    str     s0, [sp, #-16]!");
        }
		else if (operand_type == TYPE_F64) {
            emit("    str     d0, [sp, #-16]!");
        }
		else if (operands_are_i64) {
            emit("    str     x0, [sp, #-16]!");
        }
		else {
            emit("    str     w0, [sp, #-16]!");
        }

        generate_arm_expression(node->binary.right, operand_type);
        if (operand_type == TYPE_F32) {
            emit("    fmov    s1, s0");
            emit("    ldr     s0, [sp], #16");
        }
		else if (operand_type == TYPE_F64) {
            emit("    fmov    d1, d0");
            emit("    ldr     d0, [sp], #16");
        }
		else if (operands_are_i64) {
            emit("    mov     x1, x0");
            emit("    ldr     x0, [sp], #16");
        }
		else {
            emit("    mov     w1, w0");
            emit("    ldr     w0, [sp], #16");
        }

        if (is_comparison_op(node->binary.op)) {
            if (operands_are_float) {
                emit_arm_float_compare(node->binary.op, operand_type);
            }
			else {
                if (operands_are_i64) {
                    emit("    cmp     x0, x1");
                } else {
                    emit("    cmp     w0, w1");
                }
                switch (node->binary.op) {
                case TOK_LT: emit("    cset    w0, lt"); break;
                case TOK_GT: emit("    cset    w0, gt"); break;
                case TOK_EQ: emit("    cset    w0, eq"); break;
                case TOK_NEQ: emit("    cset    w0, ne"); break;
                default: error("unknown comparison operator");
                }
            }
            result_type = TYPE_I32;
        } else {
            if (operands_are_i64) {
                switch (node->binary.op) {
                case TOK_PLUS:
                    emit("    add     x0, x0, x1");
                    break;
                case TOK_MINUS:
                    emit("    sub     x0, x0, x1");
                    break;
                case TOK_STAR:
                    emit("    mul     x0, x0, x1");
                    break;
                case TOK_SLASH:
                    emit("    sdiv    x0, x0, x1");
                    break;
                default:
                    error("unknown binary operator");
                }
            } else {
                switch (node->binary.op) {
                case TOK_PLUS:
                    if (operand_type == TYPE_F32) {
                        emit("    fadd    s0, s0, s1");
                    }  
                    else if (operand_type == TYPE_F64) {
                        emit("    fadd    d0, d0, d1");
                    } else {
                        emit("    add     w0, w0, w1");
                    }
                    break;
                case TOK_MINUS:
                    if (operand_type == TYPE_F32) {
                        emit("    fsub    s0, s0, s1");
                    }  
                    else if (operand_type == TYPE_F64) {
                        emit("    fsub    d0, d0, d1");
                    } else {
                        emit("    sub     w0, w0, w1");
                    }
                    break;
                case TOK_STAR:
                    if (operand_type == TYPE_F32) {
                        emit("    fmul    s0, s0, s1");
                    } else if (operand_type == TYPE_F64) {
                        emit("    fmul    d0, d0, d1");
                    } else {
                        emit("    mul     w0, w0, w1");
                    }
                    break;
                case TOK_SLASH:
                    if (operand_type == TYPE_F32) {
                        emit("    fdiv    s0, s0, s1");
                    } else if (operand_type == TYPE_F64) {
                        emit("    fdiv    d0, d0, d1");
                    } else {
                        emit("    sdiv    w0, w0, w1");
                    }
                    break;
                default:
                    error("unknown binary operator");
                }
            }
            result_type = operand_type;
        }

        emit_arm_convert(result_type, wanted);
        break;
    }

    case NODE_CALL: {
        /*
         * AAPCS64 uses separate register sequences for integers (w0-w7)
         * and doubles (d0-d7). Save results on the stack in reverse order,
         * then load them back in argument order.
         */
        FunctionSignature signature;
        Type return_type = find_function_signature(node->call.name, &signature)
                               ? signature.return_type : TYPE_I32;
        int integer_index = 0;
        int float_index = 0;
        int i;

        /* Spill and restore full 64-bit integer/pointer registers so str
         * literals (64-bit addresses) survive a call on AAPCS64. */
        for (i = node->call.argument_count - 1; i >= 0; i--) {
            Type argument_type = call_argument_type(node, i);
            generate_arm_expression(node->call.arguments[i], argument_type);
            if (argument_type == TYPE_F32) {
                emit("    str     s0, [sp, #-16]!");
            } else if (argument_type == TYPE_F64) {
                emit("    str     d0, [sp, #-16]!");
            } else {
                emit("    str     x0, [sp, #-16]!");
            }
        }

        for (i = 0; i < node->call.argument_count; i++) {
            Type argument_type = call_argument_type(node, i);

            if (is_float_type(argument_type)) {
                if (float_index < 8) {
                    if (argument_type == TYPE_F32) {
                        emit("    ldr     s%d, [sp], #16", float_index);
                    } else {
                        emit("    ldr     d%d, [sp], #16", float_index);
                    }
                    float_index++;
                } else {
                    emit("    add     sp, sp, #16");
                }
            } else {
                if (integer_index < 8) {
                    emit("    ldr     x%d, [sp], #16", integer_index++);
                } else {
                    emit("    add     sp, sp, #16");
                }
            }
        }

        {
            char mangled[MAX_NAME * 2];
            mangle_symbol(node->call.name, mangled, sizeof(mangled));
            emit("    bl      %s", platform_symbol(mangled));
        }
        emit_arm_convert(return_type, wanted);
        break;
    }

    default:
        error_at(node->line, "unexpected node in expression");
    }
}

static void generate_arm_statement(struct ASTNode *node) {
    int i;

    switch (node->type) {
    case NODE_DEFER:
        /* Register the defer body for later execution on scope exit. */
        defer_add(node->defer_statement.body);
        break;

    case NODE_BREAK:
        if (!in_loop) {
            error_at(node->line, "break outside of loop");
        }
        emit("    b       .L%d", break_label);
        break;

    case NODE_CONTINUE:
        if (!in_loop) {
            error_at(node->line, "continue outside of loop");
        }
        emit("    b       .L%d", continue_label);
        break;

    case NODE_RETURN:
        generate_arm_expression(node->return_statement.expression,
                                current_return_type);
        if (current_return_type == TYPE_I16) {
            emit("    sxth    w0, w0");
        } else if (current_return_type == TYPE_UI16) {
            emit("    uxth    w0, w0");
        } else if (current_return_type == TYPE_I8 || current_return_type == TYPE_CHAR) {
            emit("    sxtb    w0, w0");
        } else if (current_return_type == TYPE_UI8) {
            emit("    uxtb    w0, w0");
        } else if (current_return_type == TYPE_F32) {
            /* Keep w0 populated for main/exit-code compatibility. */
            emit("    fcvtzs  w0, s0");
        } else if (current_return_type == TYPE_F64) {
            emit("    fcvtzs  w0, d0");
        }

        /* Save the return value, run deferred cleanups in LIFO order,
         * then restore the return value before returning. Defers may
         * clobber w0/x0, so we spill the result to the stack. */
        if (current_return_type == TYPE_I64) {
            emit("    str     x0, [sp, #-16]!");
        } else {
            emit("    str     w0, [sp, #-16]!");
        }
        {
            int j;
            for (j = defer_count_get() - 1; j >= 0; j--) {
                struct ASTNode *defer_body = defer_get(j);
                if (defer_body && defer_body->type == NODE_BLOCK) {
                    int k;
                    for (k = 0; k < defer_body->block.count; k++) {
                        generate_arm_statement(defer_body->block.statements[k]);
                    }
                }
            }
        }
        if (current_return_type == TYPE_I64) {
            emit("    ldr     x0, [sp], #16");
        } else {
            emit("    ldr     w0, [sp], #16");
        }

        emit("    mov     sp, x29");
        emit("    ldp     x29, x30, [sp], #16");
        emit("    ret");
        break;

    case NODE_VAR_DECL: {
        struct Local *local = add_local_desc(node->var_decl.name, node->var_decl.type,
                                             node->var_decl.pointer_depth,
                                             node->var_decl.is_heap,
                                             node->var_decl.struct_index,
                                             node->var_decl.array_length);
        if (local->array_length > 0) {
            if (node->var_decl.initializer) {
                if (node->var_decl.initializer->type != NODE_ARRAY_INIT) {
                    error_at(node->line, "expected an initializer list for array '%s'",
                             node->var_decl.name);
                }
                emit_arm_array_initializer(local, node->var_decl.initializer);
            }
            else {
                emit_arm_zero_array(local);
            }
        }
        else if (node->var_decl.initializer) {
            generate_arm_expression(node->var_decl.initializer, local->type);
            emit_arm_store_local(local);
        }
        break;
    }

    case NODE_ASSIGN: {
        if (node->assign.has_field) {
            /* struct.field = expr (or +=, -=, *=, /=) */
            struct Local *local = NULL;
            int field_i;
            int field_offset = 0;
            Type field_type = TYPE_I32;
            int addr_offset;
            int is_compound = node->assign.op != TOK_ASSIGN;

            /* Look up the struct variable by name. */
            local = find_local(node->assign.name);
            if (!local) {
                error_at(node->line, "undefined variable '%s'",
                         node->assign.name);
            }
            if (local->type != TYPE_STRUCT || local->struct_index < 0) {
                error_at(node->line, "variable '%s' is not a struct",
                         node->assign.name);
            }

            for (field_i = 0;
                 field_i < struct_defs[local->struct_index].field_count;
                 field_i++) {
                if (strcmp(struct_defs[local->struct_index].fields[field_i].name,
                           node->assign.field) == 0) {
                    field_offset = struct_defs[local->struct_index].fields[field_i].offset;
                    field_type = struct_defs[local->struct_index].fields[field_i].type;
                    break;
                }
            }
            if (field_i >= struct_defs[local->struct_index].field_count) {
                error_at(node->line,
                         "struct '%s' has no field '%s'",
                         struct_defs[local->struct_index].name, node->assign.field);
            }

            addr_offset = local->offset - field_offset;

            if (is_compound) {
                /* Load current field value */
                switch (field_type) {
                case TYPE_F64:
                    emit("    ldr     d0, [x29, #-%d]", addr_offset);
                    break;
                case TYPE_F32:
                    emit("    ldr     s0, [x29, #-%d]", addr_offset);
                    break;
                case TYPE_I16:
                    emit("    ldrsh   w0, [x29, #-%d]", addr_offset);
                    break;
                case TYPE_UI16:
                    emit("    ldrh    w0, [x29, #-%d]", addr_offset);
                    break;
                case TYPE_I8:
                case TYPE_CHAR:
                    emit("    ldrsb   w0, [x29, #-%d]", addr_offset);
                    break;
                case TYPE_UI8:
                    emit("    ldrb    w0, [x29, #-%d]", addr_offset);
                    break;
                default:
                    emit("    ldr     w0, [x29, #-%d]", addr_offset);
                    break;
                }

                /* Save current value on stack */
                if (field_type == TYPE_F32) {
                    emit("    str     s0, [sp, #-16]!");
                } else if (field_type == TYPE_F64) {
                    emit("    str     d0, [sp, #-16]!");
                } else {
                    emit("    str     w0, [sp, #-16]!");
                }

                generate_arm_expression(node->assign.expression, field_type);

                /* Move right result to register 1, restore saved value to register 0 */
                if (field_type == TYPE_F32) {
                    emit("    fmov    s1, s0");
                    emit("    ldr     s0, [sp], #16");
                } else if (field_type == TYPE_F64) {
                    emit("    fmov    d1, d0");
                    emit("    ldr     d0, [sp], #16");
                } else {
                    emit("    mov     w1, w0");
                    emit("    ldr     w0, [sp], #16");
                }

                /* Perform the operation */
                switch (node->assign.op) {
                case TOK_PLUS_ASSIGN:
                    if (field_type == TYPE_F32) emit("    fadd    s0, s0, s1");
                    else if (field_type == TYPE_F64) emit("    fadd    d0, d0, d1");
                    else emit("    add     w0, w0, w1");
                    break;
                case TOK_MINUS_ASSIGN:
                    if (field_type == TYPE_F32) emit("    fsub    s0, s0, s1");
                    else if (field_type == TYPE_F64) emit("    fsub    d0, d0, d1");
                    else emit("    sub     w0, w0, w1");
                    break;
                case TOK_STAR_ASSIGN:
                    if (field_type == TYPE_F32) emit("    fmul    s0, s0, s1");
                    else if (field_type == TYPE_F64) emit("    fmul    d0, d0, d1");
                    else emit("    mul     w0, w0, w1");
                    break;
                case TOK_SLASH_ASSIGN:
                    if (field_type == TYPE_F32) emit("    fdiv    s0, s0, s1");
                    else if (field_type == TYPE_F64) emit("    fdiv    d0, d0, d1");
                    else emit("    sdiv    w0, w0, w1");
                    break;
                default:
                    error("unknown compound assignment operator");
                }

                /* Store result back to the field */
                switch (field_type) {
                case TYPE_F64:
                    emit("    str     d0, [x29, #-%d]", addr_offset);
                    break;
                case TYPE_F32:
                    emit("    str     s0, [x29, #-%d]", addr_offset);
                    break;
                case TYPE_I8:
                case TYPE_CHAR:
                case TYPE_UI8:
                    emit("    strb    w0, [x29, #-%d]", addr_offset);
                    break;
                case TYPE_I16:
                case TYPE_UI16:
                    emit("    strh    w0, [x29, #-%d]", addr_offset);
                    break;
                default:
                    emit("    str     w0, [x29, #-%d]", addr_offset);
                    break;
                }
            } else {
                /* Simple assignment */
                generate_arm_expression(node->assign.expression, field_type);

                addr_offset = local->offset - field_offset;

                switch (field_type) {
                case TYPE_F64:
                    emit("    str     d0, [x29, #-%d]", addr_offset);
                    break;
                case TYPE_F32:
                    emit("    str     s0, [x29, #-%d]", addr_offset);
                    break;
                case TYPE_I8:
                case TYPE_CHAR:
                case TYPE_UI8:
                    emit("    strb    w0, [x29, #-%d]", addr_offset);
                    break;
                case TYPE_I16:
                case TYPE_UI16:
                    emit("    strh    w0, [x29, #-%d]", addr_offset);
                    break;
                case TYPE_STR:
                case TYPE_I64:
                    emit("    str     x0, [x29, #-%d]", addr_offset);
                    break;
                default:
                    emit("    str     w0, [x29, #-%d]", addr_offset);
                    break;
                }
            }
        } else {
            struct Local *local = find_local(node->assign.name);
            if (!local) {
                error_at(node->line, "undefined variable '%s'",
                         node->assign.name);
            }
            if (node->assign.op != TOK_ASSIGN) {
                /* Compound assignment: var op= expr */
                Type operand_type = local->type;

                /* Load current value of the variable */
                emit_arm_load_local(local, operand_type);

                /* Save current value on stack */
                if (operand_type == TYPE_F32) {
                    emit("    str     s0, [sp, #-16]!");
                } else if (operand_type == TYPE_F64) {
                    emit("    str     d0, [sp, #-16]!");
                } else {
                    emit("    str     w0, [sp, #-16]!");
                }

                /* Evaluate the right-hand side */
                generate_arm_expression(node->assign.expression, operand_type);

                /* Move right result to register 1, restore saved value to register 0 */
                if (operand_type == TYPE_F32) {
                    emit("    fmov    s1, s0");
                    emit("    ldr     s0, [sp], #16");
                } else if (operand_type == TYPE_F64) {
                    emit("    fmov    d1, d0");
                    emit("    ldr     d0, [sp], #16");
                } else {
                    emit("    mov     w1, w0");
                    emit("    ldr     w0, [sp], #16");
                }

                /* Perform the operation */
                switch (node->assign.op) {
                case TOK_PLUS_ASSIGN:
                    if (operand_type == TYPE_F32) emit("    fadd    s0, s0, s1");
                    else if (operand_type == TYPE_F64) emit("    fadd    d0, d0, d1");
                    else emit("    add     w0, w0, w1");
                    break;
                case TOK_MINUS_ASSIGN:
                    if (operand_type == TYPE_F32) emit("    fsub    s0, s0, s1");
                    else if (operand_type == TYPE_F64) emit("    fsub    d0, d0, d1");
                    else emit("    sub     w0, w0, w1");
                    break;
                case TOK_STAR_ASSIGN:
                    if (operand_type == TYPE_F32) emit("    fmul    s0, s0, s1");
                    else if (operand_type == TYPE_F64) emit("    fmul    d0, d0, d1");
                    else emit("    mul     w0, w0, w1");
                    break;
                case TOK_SLASH_ASSIGN:
                    if (operand_type == TYPE_F32) emit("    fdiv    s0, s0, s1");
                    else if (operand_type == TYPE_F64) emit("    fdiv    d0, d0, d1");
                    else emit("    sdiv    w0, w0, w1");
                    break;
                default:
                    error("unknown compound assignment operator");
                }

                emit_arm_store_local(local);
            } else {
                generate_arm_expression(node->assign.expression, local->type);
                emit_arm_store_local(local);
            }
        }
        break;
    }

    case NODE_INDEX_ASSIGN: {
        int const_index;
        struct Local *local = resolve_array_index(node->index_assign.name,
                                                 node->index_assign.index,
                                                 node->line, &const_index);
        Type elem_type = local->type;
        int is_compound = node->index_assign.op != TOK_ASSIGN;
        int is_float = local->pointer_depth == 0 && is_float_type(elem_type);
        int is_i64 = local->pointer_depth == 0 && elem_type == TYPE_I64;

        if (is_compound) {
            emit_arm_element_address(node->index_assign.name,
                                     node->index_assign.index, node->line,
                                     "x9", &const_index);
            emit_arm_load_element(elem_type, local->pointer_depth);
            emit("    str     x9, [sp, #-16]!");
            if (is_float) {
                if (elem_type == TYPE_F32) {
                    emit("    str     s0, [sp, #-16]!");
                }
                else {
                    emit("    str     d0, [sp, #-16]!");
                }
            }
            else if (is_i64) {
                emit("    str     x0, [sp, #-16]!");
            }
            else {
                emit("    str     w0, [sp, #-16]!");
            }
            generate_arm_expression(node->index_assign.expression, elem_type);
            if (is_float) {
                if (elem_type == TYPE_F32) {
                    emit("    fmov    s1, s0");
                    emit("    ldr     s0, [sp], #16");
                }
                else {
                    emit("    fmov    d1, d0");
                    emit("    ldr     d0, [sp], #16");
                }
            }
            else if (is_i64) {
                emit("    mov     x1, x0");
                emit("    ldr     x0, [sp], #16");
            }
            else {
                emit("    mov     w1, w0");
                emit("    ldr     w0, [sp], #16");
            }
            if (is_float) {
                switch (node->index_assign.op) {
                case TOK_PLUS_ASSIGN:
                    emit(elem_type == TYPE_F32 ? "    fadd    s0, s0, s1"
                                               : "    fadd    d0, d0, d1");
                    break;
                case TOK_MINUS_ASSIGN:
                    emit(elem_type == TYPE_F32 ? "    fsub    s0, s0, s1"
                                               : "    fsub    d0, d0, d1");
                    break;
                case TOK_STAR_ASSIGN:
                    emit(elem_type == TYPE_F32 ? "    fmul    s0, s0, s1"
                                               : "    fmul    d0, d0, d1");
                    break;
                case TOK_SLASH_ASSIGN:
                    emit(elem_type == TYPE_F32 ? "    fdiv    s0, s0, s1"
                                               : "    fdiv    d0, d0, d1");
                    break;
                default: error("unknown compound assignment operator");
                }
            }
            else if (is_i64) {
                switch (node->index_assign.op) {
                case TOK_PLUS_ASSIGN: emit("    add     x0, x0, x1"); break;
                case TOK_MINUS_ASSIGN: emit("    sub     x0, x0, x1"); break;
                case TOK_STAR_ASSIGN: emit("    mul     x0, x0, x1"); break;
                case TOK_SLASH_ASSIGN: emit("    sdiv    x0, x0, x1"); break;
                default: error("unknown compound assignment operator");
                }
            }
            else {
                switch (node->index_assign.op) {
                case TOK_PLUS_ASSIGN: emit("    add     w0, w0, w1"); break;
                case TOK_MINUS_ASSIGN: emit("    sub     w0, w0, w1"); break;
                case TOK_STAR_ASSIGN: emit("    mul     w0, w0, w1"); break;
                case TOK_SLASH_ASSIGN: emit("    sdiv    w0, w0, w1"); break;
                default: error("unknown compound assignment operator");
                }
            }
            emit("    ldr     x9, [sp], #16");
        }
        else {
            generate_arm_expression(node->index_assign.expression, elem_type);
            if (is_float) {
                if (elem_type == TYPE_F32) {
                    emit("    str     s0, [sp, #-16]!");
                }
                else {
                    emit("    str     d0, [sp, #-16]!");
                }
            }
            else {
                emit("    str     x0, [sp, #-16]!");
            }
            emit_arm_element_address(node->index_assign.name,
                                     node->index_assign.index, node->line,
                                     "x9", &const_index);
            if (is_float) {
                if (elem_type == TYPE_F32) {
                    emit("    ldr     s0, [sp], #16");
                }
                else {
                    emit("    ldr     d0, [sp], #16");
                }
            }
            else {
                emit("    ldr     x0, [sp], #16");
            }
        }
        emit_arm_store_element(elem_type, local->pointer_depth);
        break;
    }

    case NODE_IF: {
        int else_label = new_label();
        int end_label = new_label();

        generate_arm_expression(node->if_statement.condition, TYPE_I32);
        emit("    cmp     w0, #0");
        emit("    b.eq    .L%d",
             node->if_statement.else_body ? else_label : end_label);

        for (i = 0; i < node->if_statement.then_body->block.count; i++) {
            generate_arm_statement(
                node->if_statement.then_body->block.statements[i]);
        }

        if (node->if_statement.else_body) {
            emit("    b       .L%d", end_label);
            emit(".L%d:", else_label);
            if (node->if_statement.else_body->type == NODE_BLOCK) {
                for (i = 0; i < node->if_statement.else_body->block.count; i++) {
                    generate_arm_statement(
                        node->if_statement.else_body->block.statements[i]);
                }
            } else {
                /* elif chain: else_body is a nested NODE_IF */
                generate_arm_statement(node->if_statement.else_body);
            }
        }

        emit(".L%d:", end_label);
        break;
    }

    /*
     * --- while loop (ARM64) ---
     *
     * Same shape as x86-64: start label, test, exit label, body, branch back.
     */
    case NODE_WHILE: {
        int start_label = new_label();
        int end_label = new_label();
        int saved_break = break_label;
        int saved_continue = continue_label;
        int saved_in_loop = in_loop;

        break_label = end_label;
        continue_label = start_label;
        in_loop = 1;

        emit(".L%d:", start_label);
        generate_arm_expression(node->while_statement.condition, TYPE_I32);
        emit("    cmp     w0, #0");
        emit("    b.eq    .L%d", end_label);

        for (i = 0; i < node->while_statement.body->block.count; i++) {
            generate_arm_statement(
                node->while_statement.body->block.statements[i]);
        }

        emit("    b       .L%d", start_label);
        emit(".L%d:", end_label);

        break_label = saved_break;
        continue_label = saved_continue;
        in_loop = saved_in_loop;
        break;
    }

    /*
     * --- for loop (ARM64) ---
     *
     * Emit the initializer once, then: condition → body → update → branch back.
     */
    case NODE_FOR: {
        int start_label = new_label();
        int update_label = new_label();
        int end_label = new_label();
        int saved_break = break_label;
        int saved_continue = continue_label;
        int saved_in_loop = in_loop;

        break_label = end_label;
        continue_label = update_label;
        in_loop = 1;

        generate_arm_statement(node->for_statement.initializer);

        emit(".L%d:", start_label);
        generate_arm_expression(node->for_statement.condition, TYPE_I32);
        emit("    cmp     w0, #0");
        emit("    b.eq    .L%d", end_label);

        for (i = 0; i < node->for_statement.body->block.count; i++) {
            generate_arm_statement(
                node->for_statement.body->block.statements[i]);
        }

        emit(".L%d:", update_label);
        generate_arm_statement(node->for_statement.update);
        emit("    b       .L%d", start_label);
        emit(".L%d:", end_label);

        break_label = saved_break;
        continue_label = saved_continue;
        in_loop = saved_in_loop;
        break;
    }

    case NODE_EXPRESSION_STATEMENT:
        generate_arm_expression(node->expression_statement.expression,
                                TYPE_I32);
        break;

    case NODE_BLOCK:
        for (i = 0; i < node->block.count; i++) {
            generate_arm_statement(node->block.statements[i]);
        }
        break;

    default:
        error_at(node->line, "unexpected statement type");
    }
}

/*
 * Emit a complete ARM64 function. x29 is the frame pointer and x30 is the
 * link register (return address), so the prologue saves both.
 */
static void generate_arm_function(struct ASTNode *function) {
    int total_frame = prepare_frame(function);
    int integer_index = 0;
    int float_index = 0;
    int i;

    current_return_type = function->function.return_type;

    emit("");
    emit("    .globl  %s", platform_symbol(function->function.name));
    emit("%s:", platform_symbol(function->function.name));
    emit("    stp     x29, x30, [sp, #-16]!");
    emit("    mov     x29, sp");

    if (total_frame > 0) {
        emit("    sub     sp, sp, #%d", total_frame);
    }

    for (i = 0; i < function->function.parameter_count; i++) {
        Type type = function->function.parameter_types[i];

        if (is_float_type(type)) {
            if (float_index < 8) {
                if (type == TYPE_F32) {
                    emit("    str     s%d, [x29, #-%d]",
                         float_index, locals[i].offset);
                } else {
                    emit("    str     d%d, [x29, #-%d]",
                         float_index, locals[i].offset);
                }
                float_index++;
            }
        } else if (integer_index < 8) {
            switch (type) {
            case TYPE_I16:
                emit("    strh    w%d, [x29, #-%d]",
                     integer_index, locals[i].offset);
                break;
            case TYPE_CHAR:
                emit("    strb    w%d, [x29, #-%d]",
                     integer_index, locals[i].offset);
                break;
            case TYPE_STR:
                emit("    str     x%d, [x29, #-%d]",
                     integer_index, locals[i].offset);
                break;
            default:
                if (locals[i].pointer_depth > 0) {
                    emit("    str     x%d, [x29, #-%d]",
                         integer_index, locals[i].offset);
                } else {
                    emit("    str     w%d, [x29, #-%d]",
                         integer_index, locals[i].offset);
                }
                break;
            }
            integer_index++;
        }
    }

    for (i = 0; i < function->function.body->block.count; i++) {
        generate_arm_statement(function->function.body->block.statements[i]);
    }

    /* Run deferred cleanups in LIFO order before the implicit return. */
    {
        int j;
        for (j = defer_count_get() - 1; j >= 0; j--) {
            struct ASTNode *defer_body = defer_get(j);
            if (defer_body && defer_body->type == NODE_BLOCK) {
                int k;
                for (k = 0; k < defer_body->block.count; k++) {
                    generate_arm_statement(defer_body->block.statements[k]);
                }
            }
        }
    }

    /* Functions without a return statement return 0. */
    emit("    mov     w0, #0");
    if (current_return_type == TYPE_F32) {
        emit("    fmov    s0, wzr");
    } else if (current_return_type == TYPE_F64) {
        emit("    fmov    d0, xzr");
    }
    emit("    mov     sp, x29");
    emit("    ldp     x29, x30, [sp], #16");
    emit("    ret");

    free_locals();
}

void generate_arm_program(struct ASTNode *program) {
    int i;

    float_literal_count = 0;
    emit("    .text");

    for (i = 0; i < program->program.function_count; i++) {
        struct ASTNode *function = program->program.functions[i];
        if (function->type == NODE_STRUCT_DECL ||
            function->type == NODE_ENUM_DECL ||
            !function->function.body) {
            continue;
        }
        generate_arm_function(function);
    }

    if (float_literal_count > 0 || string_literal_count > 0) {
        emit("");
        emit_readonly_data_section();
        emit("    .p2align 3");
        for (i = 0; i < float_literal_count; i++) {
            emit("%s:", float_label(i));
            if (float_literals[i].is_f32) {
                float value = (float)float_literals[i].value;
                uint32_t bits;
                memcpy(&bits, &value, sizeof(bits));
                emit("    .long 0x%08x", (unsigned)bits);
            } else {
                uint64_t bits;
                memcpy(&bits, &float_literals[i].value, sizeof(bits));
                emit("    .quad 0x%016llx", (unsigned long long)bits);
            }
        }
        for (i = 0; i < string_literal_count; i++) {
            int j;
            emit("%s:", string_label(i));
            for (j = 0; string_literals[i].value[j] != '\0'; j++) {
                emit("    .byte %d", (unsigned char)string_literals[i].value[j]);
            }
            emit("    .byte 0");
        }
    }

    emit_elf_notes();
}
