/*
 * x86.c - x86-64 code generator (System V AMD64 ABI).
 *
 * Integer results live in eax; double results live in xmm0. Local variables
 * are stored at [rbp - offset].
 *
 * Part of the Drift compiler, split out of the original monolithic drift.c.
 * See drift.h for the shared declarations.
 *
 * --- Changes for while/for loops ---
 *
 * generate_x86_statement() now handles NODE_WHILE and NODE_FOR:
 *
 *   while:
 *     .Lstart:
 *       <condition>          ; test eax, eax
 *       je      .Lend
 *       <body>
 *       jmp     .Lstart
 *     .Lend:
 *
 *   for:
 *     <initializer>          ; emitted once before the loop
 *     .Lstart:
 *       <condition>          ; test eax, eax
 *       je      .Lend
 *       <body>
 *       <update>             ; i = i + 1
 *       jmp     .Lstart
 *     .Lend:
 */

#include "../core/drift.h"
#include <string.h>

/* The return type of the function currently being emitted. */
static Type current_return_type;

/* Forward declarations (mutually recursive expression/statement). */
static void generate_x86_expression(struct ASTNode *node, Type wanted);
static void generate_x86_statement(struct ASTNode *node);

/* Current break/continue targets for nested loop statements.
 * Set when entering a while/for loop, restored when leaving.
 * break_label = label to jump to on break
 * continue_label = label to jump to on continue */
static int break_label;
static int continue_label;
static int in_loop;

/* Integer results live in eax; float results live in xmm0. */
static void emit_x86_convert(Type from, Type to) {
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
        emit("    cvtss2sd xmm0, xmm0");
    } else if (from == TYPE_F64 && to == TYPE_F32) {
        emit("    cvtsd2ss xmm0, xmm0");
    } else if (is_float_type(from)) {
        if (from == TYPE_F32) {
            if (to == TYPE_I64) {
                emit("    cvttss2si rax, xmm0");
            } else {
                emit("    cvttss2si eax, xmm0");
            }
        } else {
            if (to == TYPE_I64) {
                emit("    cvttsd2si rax, xmm0");
            } else {
                emit("    cvttsd2si eax, xmm0");
            }
        }
    } else if (is_float_type(to)) {
        if (to == TYPE_F32) {
            if (from == TYPE_I64) {
                emit("    cvtsi2ss xmm0, rax");
            } else {
                emit("    cvtsi2ss xmm0, eax");
            }
        } else {
            if (from == TYPE_I64) {
                emit("    cvtsi2sd xmm0, rax");
            } else {
                emit("    cvtsi2sd xmm0, eax");
            }
        }
    }
}

/* Load a local into eax (or xmm0 for floats), sign-extending narrow types. */
static void emit_x86_load_local(struct Local *local, Type wanted) {
    if (local->pointer_depth > 0) {
        emit("    mov     rax, QWORD PTR [rbp-%d]", local->offset);
        return;
    }
    switch (local->type) {
    case TYPE_F64:
        emit("    movsd   xmm0, QWORD PTR [rbp-%d]", local->offset);
        break;
    case TYPE_F32:
        emit("    movss   xmm0, DWORD PTR [rbp-%d]", local->offset);
        break;
    case TYPE_I16:
        emit("    movsx   eax, WORD PTR [rbp-%d]", local->offset);
        break;
    case TYPE_UI16:
        emit("    movzx   eax, WORD PTR [rbp-%d]", local->offset);
        break;
    case TYPE_I8:
    case TYPE_CHAR:
        emit("    movsx   eax, BYTE PTR [rbp-%d]", local->offset);
        break;
    case TYPE_UI8:
        emit("    movzx   eax, BYTE PTR [rbp-%d]", local->offset);
        break;
    case TYPE_STR:
        emit("    mov     rax, QWORD PTR [rbp-%d]", local->offset);
        break;
    case TYPE_I64:
        emit("    mov     rax, QWORD PTR [rbp-%d]", local->offset);
        break;
    default:
        emit("    mov     eax, DWORD PTR [rbp-%d]", local->offset);
        break;
    }

    emit_x86_convert(local->type, wanted);
}

/* Store the low bits of eax/xmm0 according to the variable's type. */
static void emit_x86_store_local(struct Local *local) {
    if (local->pointer_depth > 0) {
        emit("    mov     QWORD PTR [rbp-%d], rax", local->offset);
        return;
    }
    switch (local->type) {
    case TYPE_F64:
        emit("    movsd   QWORD PTR [rbp-%d], xmm0", local->offset);
        break;
    case TYPE_F32:
        emit("    movss   DWORD PTR [rbp-%d], xmm0", local->offset);
        break;
    case TYPE_I8:
        emit("    mov     BYTE PTR  [rbp-%d], al", local->offset);
        break;
    case TYPE_UI8:
        emit("    mov     BYTE PTR  [rbp-%d], al", local->offset);
        break;
    case TYPE_I16:
        emit("    mov     WORD PTR [rbp-%d], ax", local->offset);
        break;
    case TYPE_UI16:
        emit("    mov     WORD PTR [rbp-%d], ax", local->offset);
        break;
    case TYPE_CHAR:
        emit("    mov     BYTE PTR [rbp-%d], al", local->offset);
        break;
    case TYPE_STR:
        emit("    mov     QWORD PTR [rbp-%d], rax", local->offset);
        break;
    case TYPE_I64:
        emit("    mov     QWORD PTR [rbp-%d], rax", local->offset);
        break;
    default:
        emit("    mov     DWORD PTR [rbp-%d], eax", local->offset);
        break;
    }
}

/*
 * Float comparisons use ucomiss/ucomisd. The parity flag marks unordered
 * (NaN) results, so equality excludes it and inequality includes it.
 */
static void emit_x86_float_compare(DriftTokenType op, Type float_type) {
    if (float_type == TYPE_F32) {
        emit("    ucomiss xmm0, xmm1");
    } else {
        emit("    ucomisd xmm0, xmm1");
    }

    switch (op) {
    case TOK_LT:
        emit("    setb    al");
        emit("    setnp   dl");
        emit("    and     al, dl");
        break;
    case TOK_GT:
        emit("    seta    al");
        break;
    case TOK_EQ:
        emit("    sete    al");
        emit("    setnp   dl");
        emit("    and     al, dl");
        break;
    case TOK_NEQ:
        emit("    setne   al");
        emit("    setp    dl");
        emit("    or      al, dl");
        break;
    default:
        error("unknown comparison operator");
    }

    emit("    movzx   eax, al");
}

/*
 * Compute the address of array[index] into rdx (or another register when
 * requested). Constant indices are folded into the displacement; dynamic
 * indices are scaled by the packed element size at runtime.
 */
static struct Local *emit_x86_element_address(const char *name,
                                              struct ASTNode *index,
                                              int line, const char *addr_reg,
                                              int *const_index_out) {
    struct Local *local = resolve_array_index(name, index, line, const_index_out);
    int size = local->element_size;

    if (*const_index_out >= 0) {
        int byte_offset = (*const_index_out) * size;
        emit("    lea     rdx, [rbp-%d]", local->offset - byte_offset);
    } else {
        generate_x86_expression(index, TYPE_I32);
        emit("    movsxd  rax, eax");
        if (size > 1 && (size & (size - 1)) == 0) {
            int shift = 0;
            while ((1 << shift) < size) {
                shift++;
            }
            emit("    shl     rax, %d", shift);
        } else if (size > 1) {
            emit("    mov     rcx, %d", size);
            emit("    imul    rax, rcx");
        }
        emit("    lea     rdx, [rbp-%d]", local->offset);
        emit("    add     rdx, rax");
    }
    if (strcmp(addr_reg, "rdx") != 0) {
        emit("    mov     %s, rdx", addr_reg);
    }
    return local;
}

/* Load one array element from [rdx] into eax/rax or xmm0. */
static void emit_x86_load_element(Type type, int pointer_depth) {
    if (pointer_depth > 0) {
        emit("    mov     rax, QWORD PTR [rdx]");
        return;
    }
    switch (type) {
    case TYPE_F64:
        emit("    movsd   xmm0, QWORD PTR [rdx]");
        break;
    case TYPE_F32:
        emit("    movss   xmm0, DWORD PTR [rdx]");
        break;
    case TYPE_I16:
        emit("    movsx   eax, WORD PTR [rdx]");
        break;
    case TYPE_UI16:
        emit("    movzx   eax, WORD PTR [rdx]");
        break;
    case TYPE_I8:
    case TYPE_CHAR:
        emit("    movsx   eax, BYTE PTR [rdx]");
        break;
    case TYPE_UI8:
    case TYPE_BOOL:
        emit("    movzx   eax, BYTE PTR [rdx]");
        break;
    case TYPE_I64:
    case TYPE_STR:
        emit("    mov     rax, QWORD PTR [rdx]");
        break;
    default:
        emit("    mov     eax, DWORD PTR [rdx]");
        break;
    }
}

/* Store one array element from eax/rax or xmm0 into [rdx]. */
static void emit_x86_store_element(Type type, int pointer_depth) {
    if (pointer_depth > 0) {
        emit("    mov     QWORD PTR [rdx], rax");
        return;
    }
    switch (type) {
    case TYPE_F64:
        emit("    movsd   QWORD PTR [rdx], xmm0");
        break;
    case TYPE_F32:
        emit("    movss   DWORD PTR [rdx], xmm0");
        break;
    case TYPE_I8:
    case TYPE_UI8:
    case TYPE_CHAR:
    case TYPE_BOOL:
        emit("    mov     BYTE PTR [rdx], al");
        break;
    case TYPE_I16:
    case TYPE_UI16:
        emit("    mov     WORD PTR [rdx], ax");
        break;
    case TYPE_I64:
    case TYPE_STR:
        emit("    mov     QWORD PTR [rdx], rax");
        break;
    default:
        emit("    mov     DWORD PTR [rdx], eax");
        break;
    }
}

/* Zero-initialise the whole array (omitted initializers stay zero). */
static void emit_x86_zero_array(struct Local *local) {
    int label_start = new_label();
    int label_end = new_label();
    int size = local->array_length * local->element_size;

    emit("    lea     rdx, [rbp-%d]", local->offset);
    emit("    xor     ecx, ecx");
    emit(".L%d:", label_start);
    emit("    cmp     ecx, %d", size);
    emit("    jae     .L%d", label_end);
    emit("    mov     BYTE PTR [rdx + rcx], 0");
    emit("    inc     ecx");
    emit("    jmp     .L%d", label_start);
    emit(".L%d:", label_end);
}

static void emit_x86_array_initializer(struct Local *local,
                                       struct ASTNode *init) {
    int i;
    emit_x86_zero_array(local);
    for (i = 0; i < init->array_init.count; i++) {
        int addr_offset = local->offset - i * local->element_size;
        int is_float = local->pointer_depth == 0 && is_float_type(local->type);

        generate_x86_expression(init->array_init.elements[i], local->type);
        if (is_float) {
            emit("    sub     rsp, 8");
            if (local->type == TYPE_F32) {
                emit("    movss   DWORD PTR [rsp], xmm0");
            }
            else {
                emit("    movsd   QWORD PTR [rsp], xmm0");
            }
        }
        else {
            emit("    push    rax");
        }
        emit("    lea     rdx, [rbp-%d]", addr_offset);
        if (is_float) {
            if (local->type == TYPE_F32) {
                emit("    movss   xmm0, DWORD PTR [rsp]");
            }
            else {
                emit("    movsd   xmm0, QWORD PTR [rsp]");
            }
            emit("    add     rsp, 8");
        }
        else {
            emit("    pop     rax");
        }
        emit_x86_store_element(local->type, local->pointer_depth);
    }
}

/* Materialise an integer constant (literal or enumerator) and convert. */
static void emit_x86_int_constant(int value, Type wanted) {
    if (wanted == TYPE_I64) {
        emit("    mov     rax, %d", value);
    } else {
        emit("    mov     eax, %d", value);
        emit_x86_convert(TYPE_I32, wanted);
    }
}

/*
 * Generate an expression, leaving the result in eax for integer types or
 * xmm0 for f64. `wanted` lets literals and integer variables adapt to a
 * floating-point context, e.g. `f64 x = 1 + 2.5;`.
 */
static void generate_x86_expression(struct ASTNode *node, Type wanted) {
    switch (node->type) {
    case NODE_NUMBER:
        emit_x86_int_constant(node->number.value, wanted);
        break;

    case NODE_NULL:
        /* null pointer value: a zero address */
        emit("    xor     eax, eax");
        break;

    case NODE_STRING: {
        int index = node->string.index;
        emit("    lea     rax, [rip + %s]", string_label(index));
        break;
    }

    case NODE_FNUMBER: {
        Type literal_type =
            node->float_number.is_f32 ? TYPE_F32 : TYPE_F64;
        int index = add_float_literal(node->float_number.value,
                                      node->float_number.is_f32);

        if (literal_type == TYPE_F32) {
            emit("    movss   xmm0, DWORD PTR [rip + %s]",
                 float_label(index));
        } else {
            emit("    movsd   xmm0, QWORD PTR [rip + %s]",
                 float_label(index));
        }
        emit_x86_convert(literal_type, wanted);
        break;
    }

    case NODE_IDENTIFIER: {
        struct Local *local = find_local(node->identifier.name);
        int enum_value;
        if (!local) {
            if (find_enum_constant(node->identifier.name, &enum_value)) {
                emit_x86_int_constant(enum_value, wanted);
                break;
            }
            error_at(node->line, "undefined variable '%s'",
                     node->identifier.name);
        }
        emit_x86_load_local(local, wanted);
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

        /* Field address = [rbp - local->offset + field_offset]
         *               = [rbp - (local->offset - field_offset)] */
        addr_offset = local->offset - field_offset;

        switch (field_type) {
        case TYPE_F64:
            emit("    movsd   xmm0, QWORD PTR [rbp-%d]", addr_offset);
            break;
        case TYPE_F32:
            emit("    movss   xmm0, DWORD PTR [rbp-%d]", addr_offset);
            break;
        case TYPE_I16:
            emit("    movsx   eax, WORD PTR [rbp-%d]", addr_offset);
            break;
        case TYPE_UI16:
            emit("    movzx   eax, WORD PTR [rbp-%d]", addr_offset);
            break;
        case TYPE_I8:
        case TYPE_CHAR:
            emit("    movsx   eax, BYTE PTR [rbp-%d]", addr_offset);
            break;
        case TYPE_UI8:
            emit("    movzx   eax, BYTE PTR [rbp-%d]", addr_offset);
            break;
        case TYPE_STR:
            emit("    mov     rax, QWORD PTR [rbp-%d]", addr_offset);
            break;
        default:
            emit("    mov     eax, DWORD PTR [rbp-%d]", addr_offset);
            break;
        }

        emit_x86_convert(field_type, wanted);
        break;
    }

    case NODE_NAMESPACE_ACCESS: {
        /* A qualified identifier used as a value resolves like a variable
         * read, looking up the bare name after the namespace. */
        struct Local *local = find_local(node->namespace_access.name);
        if (!local) {
            error_at(node->line, "undefined variable '%s'",
                     node->namespace_access.name);
        }
        emit_x86_load_local(local, wanted);
        break;
    }

    case NODE_INDEX: {
        struct ASTNode *base = node->index.base;
        int const_index;
        struct Local *local;
        if (!base || base->type != NODE_IDENTIFIER) {
            error_at(node->line, "array subscript requires a variable");
        }
        local = emit_x86_element_address(base->identifier.name,
                                         node->index.index, node->line,
                                         "rdx", &const_index);
        emit_x86_load_element(local->type, local->pointer_depth);
        if (local->pointer_depth == 0) {
            emit_x86_convert(local->type, wanted);
        }
        break;
    }

    case NODE_ADDR: {
        /* address-of: locals and array elements */
        if (node->unary.operand->type == NODE_IDENTIFIER) {
            struct Local *local = find_local(node->unary.operand->identifier.name);
            if (!local) {
                error_at(node->line, "undefined variable '%s'",
                         node->unary.operand->identifier.name);
            }
            emit("    lea     rax, [rbp-%d]", local->offset);
        } else if (node->unary.operand->type == NODE_INDEX) {
            struct ASTNode *index_node = node->unary.operand;
            struct ASTNode *base = index_node->index.base;
            int const_index;
            if (!base || base->type != NODE_IDENTIFIER) {
                error_at(node->line, "array subscript requires a variable");
            }
            emit_x86_element_address(base->identifier.name,
                                     index_node->index.index, node->line,
                                     "rax", &const_index);
        } else {
            error_at(node->line, "address-of requires a local variable");
        }
        break;
    }

    case NODE_DEREF: {
        /* evaluate pointer then load through it */
        struct Local *local = NULL;
        generate_x86_expression(node->unary.operand, TYPE_I32);
        /* rax holds pointer */
        if (node->unary.operand->type == NODE_IDENTIFIER) {
            local = find_local(node->unary.operand->identifier.name);
        }
        if (local && local->pointer_depth == 1) {
            switch (local->type) {
            case TYPE_I8:
            case TYPE_CHAR:
            case TYPE_BOOL:
                emit("    movsx   eax, BYTE PTR [rax]");
                break;
            case TYPE_UI8:
                emit("    movzx   eax, BYTE PTR [rax]");
                break;
            case TYPE_I16:
                emit("    movsx   eax, WORD PTR [rax]");
                break;
            case TYPE_UI16:
                emit("    movzx   eax, WORD PTR [rax]");
                break;
            case TYPE_F32:
                emit("    movss   xmm0, DWORD PTR [rax]");
                break;
            case TYPE_F64:
                emit("    movsd   xmm0, QWORD PTR [rax]");
                break;
            case TYPE_STR:
                emit("    mov     rax, QWORD PTR [rax]");
                break;
            default:
                emit("    mov     eax, DWORD PTR [rax]");
                break;
            }
        } else if (local && local->pointer_depth > 1) {
            emit("    mov     rax, QWORD PTR [rax]");
        } else {
            /* fallback: load 32-bit */
            emit("    mov     eax, DWORD PTR [rax]");
        }
        (void)wanted;
        break;
    }

    case NODE_BINARY: {
        Type operand_type = binary_operand_type(node);
        int operands_are_float = is_float_type(operand_type);
        int operands_are_i64 = (operand_type == TYPE_I64);
        Type result_type;

        /*
         * Evaluate left, save it, evaluate right, then bring left back.
         * Floating-point values are saved in an eight-byte stack slot; f32
         * only uses the low four bytes. i64 uses the full 64-bit register.
         */
        generate_x86_expression(node->binary.left, operand_type);
        if (operands_are_float) {
            emit("    sub     rsp, 8");
            if (operand_type == TYPE_F32) {
                emit("    movss   DWORD PTR [rsp], xmm0");
            } else {
                emit("    movsd   QWORD PTR [rsp], xmm0");
            }
        } else {
            emit("    push    rax");
        }

        generate_x86_expression(node->binary.right, operand_type);
        if (operands_are_float) {
            /* Keep right in xmm1 and restore left into xmm0. */
            if (operand_type == TYPE_F32) {
                emit("    movss   xmm1, xmm0");
                emit("    movss   xmm0, DWORD PTR [rsp]");
            } else {
                emit("    movsd   xmm1, xmm0");
                emit("    movsd   xmm0, QWORD PTR [rsp]");
            }
            emit("    add     rsp, 8");
        } else {
            if (operands_are_i64) {
                emit("    mov     rcx, rax");
            } else {
                emit("    mov     ecx, eax");
            }
            emit("    pop     rax");
        }

        if (is_comparison_op(node->binary.op)) {
            if (operands_are_float) {
                emit_x86_float_compare(node->binary.op, operand_type);
            } else {
                if (operands_are_i64) {
                    emit("    cmp     rax, rcx");
                } else {
                    emit("    cmp     eax, ecx");
                }
                switch (node->binary.op) {
                case TOK_LT:
                    emit("    setl    al");
                    emit("    movzx   eax, al");
                    break;
                case TOK_GT:
                    emit("    setg    al");
                    emit("    movzx   eax, al");
                    break;
                case TOK_EQ:
                    emit("    sete    al");
                    emit("    movzx   eax, al");
                    break;
                case TOK_NEQ:
                    emit("    setne   al");
                    emit("    movzx   eax, al");
                    break;
                default:
                    error("unknown comparison operator");
                }
            }
            result_type = TYPE_I32;
        } else {
            if (operands_are_i64) {
                switch (node->binary.op) {
                case TOK_PLUS:
                    emit("    add     rax, rcx");
                    break;
                case TOK_MINUS:
                    emit("    sub     rax, rcx");
                    break;
                case TOK_STAR:
                    emit("    imul    rax, rcx");
                    break;
                case TOK_SLASH:
                    emit("    cqo");
                    emit("    idiv    rcx");
                    break;
                default:
                    error("unknown binary operator");
                }
            } else {
                switch (node->binary.op) {
                case TOK_PLUS:
                    if (operand_type == TYPE_F32) {
                        emit("    addss   xmm0, xmm1");
                    } else if (operand_type == TYPE_F64) {
                        emit("    addsd   xmm0, xmm1");
                    } else {
                        emit("    add     eax, ecx");
                    }
                    break;
                case TOK_MINUS:
                    if (operand_type == TYPE_F32) {
                        emit("    subss   xmm0, xmm1");
                    } else if (operand_type == TYPE_F64) {
                        emit("    subsd   xmm0, xmm1");
                    } else {
                        emit("    sub     eax, ecx");
                    }
                    break;
                case TOK_STAR:
                    if (operand_type == TYPE_F32) {
                        emit("    mulss   xmm0, xmm1");
                    } else if (operand_type == TYPE_F64) {
                        emit("    mulsd   xmm0, xmm1");
                    } else {
                        emit("    imul    eax, ecx");
                    }
                    break;
                case TOK_SLASH:
                    if (operand_type == TYPE_F32) {
                        emit("    divss   xmm0, xmm1");
                    } else if (operand_type == TYPE_F64) {
                        emit("    divsd   xmm0, xmm1");
                    } else {
                        emit("    cdq");
                        emit("    idiv    ecx");
                    }
                    break;
                default:
                    error("unknown binary operator");
                }
            }
            result_type = operand_type;
        }

        emit_x86_convert(result_type, wanted);
        break;
    }

    case NODE_CALL: {
        const char *integer_registers[] =
            {"rdi", "rsi", "rdx", "rcx", "r8", "r9"};
        FunctionSignature signature;
        Type return_type;
        int integer_index = 0;
        int float_index = 0;
        int i;

        return_type = find_function_signature(node->call.name, &signature)
                          ? signature.return_type : TYPE_I32;

        if (strcmp(node->call.name, "move") == 0) {
            if (node->call.argument_count != 1) {
                error_at(node->line, "move() expects exactly one argument");
            }
            generate_x86_expression(node->call.arguments[0], TYPE_I32);
            break;
        }

        if (strcmp(node->call.name, "free") == 0) {
            if (node->call.argument_count != 1) {
                error_at(node->line, "free() expects exactly one argument");
            }
            generate_x86_expression(node->call.arguments[0], TYPE_I32);
            emit("    mov     rdi, rax");
            emit("    xor     eax, eax");
            emit("    call    %s", platform_symbol("free"));
            break;
        }

        /*
         * System V uses separate register sequences for integers (rdi...)
         * and doubles (xmm0...). Generate in reverse, save each result on
         * the stack, then load the registers in argument order.
         */
        for (i = node->call.argument_count - 1; i >= 0; i--) {
            Type argument_type = call_argument_type(node, i);
            generate_x86_expression(node->call.arguments[i], argument_type);
            if (is_float_type(argument_type)) {
                emit("    sub     rsp, 8");
                if (argument_type == TYPE_F32) {
                    emit("    movss   DWORD PTR [rsp], xmm0");
                } else {
                    emit("    movsd   QWORD PTR [rsp], xmm0");
                }
            } else {
                emit("    push    rax");
            }
        }

        for (i = 0; i < node->call.argument_count; i++) {
            Type argument_type = call_argument_type(node, i);

            if (is_float_type(argument_type)) {
                if (float_index < 8) {
                    if (argument_type == TYPE_F32) {
                        emit("    movss   xmm%d, DWORD PTR [rsp]",
                             float_index);
                    } else {
                        emit("    movsd   xmm%d, QWORD PTR [rsp]",
                             float_index);
                    }
                    float_index++;
                }
                emit("    add     rsp, 8");
            } else {
                if (integer_index < 6) {
                    emit("    pop     %s",
                         integer_registers[integer_index++]);
                } else {
                    emit("    add     rsp, 8");
                }
            }
        }

        emit("    xor     eax, eax");
        {
            char mangled[MAX_NAME * 2];
            mangle_symbol(node->call.name, mangled, sizeof(mangled));
            emit("    call    %s", platform_symbol(mangled));
        }
        emit_x86_convert(return_type, wanted);
        break;
    }

    default:
        error_at(node->line, "unexpected node in expression");
    }
}

static void generate_x86_statement(struct ASTNode *node) {
    int i;

    switch (node->type) {
    case NODE_DEFER:
        /* Register the defer body for later execution on scope exit.
         * The body itself is not emitted here; it will be emitted
         * in reverse order before each return and at function end. */
        defer_add(node->defer_statement.body);
        break;

    case NODE_BREAK:
        if (!in_loop) {
            error_at(node->line, "break outside of loop");
        }
        emit("    jmp     .L%d", break_label);
        break;

    case NODE_CONTINUE:
        if (!in_loop) {
            error_at(node->line, "continue outside of loop");
        }
        emit("    jmp     .L%d", continue_label);
        break;

    case NODE_RETURN:
        generate_x86_expression(node->return_statement.expression,
                                current_return_type);
        if (current_return_type == TYPE_I16) {
            emit("    movsx   eax, ax");
        } else if (current_return_type == TYPE_UI16) {
            emit("    movzx   eax, ax");
        } else if (current_return_type == TYPE_I8 || current_return_type == TYPE_CHAR) {
            emit("    movsx   eax, al");
        } else if (current_return_type == TYPE_UI8) {
            emit("    movzx   eax, al");
        } else if (current_return_type == TYPE_F32) {
            /* Keep eax populated for main/exit-code compatibility. */
            emit("    cvttss2si eax, xmm0");
        } else if (current_return_type == TYPE_F64) {
            emit("    cvttsd2si eax, xmm0");
        }

        /* Save the return value, run deferred cleanups in LIFO order,
         * then restore the return value before returning. Defers may
         * clobber eax/rax/xmm0, so we spill the result to the stack. */
        emit("    sub     rsp, 8");
        if (is_float_type(current_return_type)) {
            if (current_return_type == TYPE_F32) {
                emit("    movss   DWORD PTR [rsp], xmm0");
            } else {
                emit("    movsd   QWORD PTR [rsp], xmm0");
            }
        } else if (current_return_type == TYPE_I64) {
            emit("    mov     QWORD PTR [rsp], rax");
        } else {
            emit("    mov     DWORD PTR [rsp], eax");
        }
        {
            int j;
            for (j = defer_count_get() - 1; j >= 0; j--) {
                struct ASTNode *defer_body = defer_get(j);
                if (defer_body && defer_body->type == NODE_BLOCK) {
                    int k;
                    for (k = 0; k < defer_body->block.count; k++) {
                        generate_x86_statement(defer_body->block.statements[k]);
                    }
                }
            }
        }
        if (is_float_type(current_return_type)) {
            if (current_return_type == TYPE_F32) {
                emit("    movss   xmm0, DWORD PTR [rsp]");
            } else {
                emit("    movsd   xmm0, QWORD PTR [rsp]");
            }
        } else if (current_return_type == TYPE_I64) {
            emit("    mov     rax, QWORD PTR [rsp]");
        } else {
            emit("    mov     eax, DWORD PTR [rsp]");
        }
        emit("    add     rsp, 8");

        emit("    leave");
        emit("    ret");
        break;

    case NODE_VAR_DECL: {
        struct Local *local = add_local_desc(node->var_decl.name,
                                             node->var_decl.type,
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
                emit_x86_array_initializer(local, node->var_decl.initializer);
            }
            else {
                emit_x86_zero_array(local);
            }
        }
        else if (local->is_heap && local->pointer_depth == 1) {
            int init_is_pointer = 0;
            if (node->var_decl.initializer &&
                node->var_decl.initializer->type == NODE_CALL &&
                strcmp(node->var_decl.initializer->call.name, "move") == 0) {
                init_is_pointer = 1;
            }
            if (!init_is_pointer && node->var_decl.initializer &&
                node->var_decl.initializer->type == NODE_CALL) {
                struct ASTNode *fn = find_function(node->var_decl.initializer->call.name);
                if (fn && fn->function.return_is_heap && fn->function.return_pointer_depth > 0) {
                    init_is_pointer = 1;
                }
            }
            if (init_is_pointer) {
                /* ownership transfer: take pointer directly */
                generate_x86_expression(node->var_decl.initializer, local->type);
                emit_x86_store_local(local);
            } else {
                int size = type_desc_size(local->type, 0);
                /* allocate heap storage */
                emit("    mov     edi, %d", size);
                emit("    xor     eax, eax");
                emit("    call    %s", platform_symbol("malloc"));
                emit("    mov     QWORD PTR [rbp-%d], rax", local->offset);
                if (node->var_decl.initializer) {
                    /* store initializer into allocated memory */
                    emit("    push    rax");
                    generate_x86_expression(node->var_decl.initializer, local->type);
                    emit("    pop     rdx");
                    switch (local->type) {
                    case TYPE_I8:
                    case TYPE_CHAR:
                    case TYPE_BOOL:
                        emit("    mov     BYTE PTR [rdx], al");
                        break;
                    case TYPE_I16:
                        emit("    mov     WORD PTR [rdx], ax");
                        break;
                    case TYPE_F32:
                        emit("    movss   DWORD PTR [rdx], xmm0");
                        break;
                    case TYPE_F64:
                        emit("    movsd   QWORD PTR [rdx], xmm0");
                        break;
                    default:
                        emit("    mov     DWORD PTR [rdx], eax");
                        break;
                    }
                }
            }
        } else if (node->var_decl.initializer) {
            generate_x86_expression(node->var_decl.initializer, local->type);
            emit_x86_store_local(local);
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
                    emit("    movsd   xmm0, QWORD PTR [rbp-%d]", addr_offset);
                    break;
                case TYPE_F32:
                    emit("    movss   xmm0, DWORD PTR [rbp-%d]", addr_offset);
                    break;
                case TYPE_I16:
                    emit("    movsx   eax, WORD PTR [rbp-%d]", addr_offset);
                    break;
                case TYPE_UI16:
                    emit("    movzx   eax, WORD PTR [rbp-%d]", addr_offset);
                    break;
                case TYPE_I8:
                case TYPE_CHAR:
                    emit("    movsx   eax, BYTE PTR [rbp-%d]", addr_offset);
                    break;
                case TYPE_UI8:
                    emit("    movzx   eax, BYTE PTR [rbp-%d]", addr_offset);
                    break;
                default:
                    emit("    mov     eax, DWORD PTR [rbp-%d]", addr_offset);
                    break;
                }

                if (is_float_type(field_type)) {
                    emit("    sub     rsp, 8");
                    if (field_type == TYPE_F32) {
                        emit("    movss   DWORD PTR [rsp], xmm0");
                    } else {
                        emit("    movsd   QWORD PTR [rsp], xmm0");
                    }
                } else {
                    emit("    push    rax");
                }

                generate_x86_expression(node->assign.expression, field_type);

                if (is_float_type(field_type)) {
                    if (field_type == TYPE_F32) {
                        emit("    movss   xmm1, xmm0");
                        emit("    movss   xmm0, DWORD PTR [rsp]");
                    } else {
                        emit("    movsd   xmm1, xmm0");
                        emit("    movsd   xmm0, QWORD PTR [rsp]");
                    }
                    emit("    add     rsp, 8");
                } else {
                    emit("    mov     ecx, eax");
                    emit("    pop     rax");
                }

                switch (node->assign.op) {
                case TOK_PLUS_ASSIGN:
                    if (field_type == TYPE_F32) emit("    addss   xmm0, xmm1");
                    else if (field_type == TYPE_F64) emit("    addsd   xmm0, xmm1");
                    else emit("    add     eax, ecx");
                    break;
                case TOK_MINUS_ASSIGN:
                    if (field_type == TYPE_F32) emit("    subss   xmm0, xmm1");
                    else if (field_type == TYPE_F64) emit("    subsd   xmm0, xmm1");
                    else emit("    sub     eax, ecx");
                    break;
                case TOK_STAR_ASSIGN:
                    if (field_type == TYPE_F32) emit("    mulss   xmm0, xmm1");
                    else if (field_type == TYPE_F64) emit("    mulsd   xmm0, xmm1");
                    else emit("    imul    eax, ecx");
                    break;
                case TOK_SLASH_ASSIGN:
                    if (field_type == TYPE_F32) emit("    divss   xmm0, xmm1");
                    else if (field_type == TYPE_F64) emit("    divsd   xmm0, xmm1");
                    else { emit("    cdq"); emit("    idiv    ecx"); }
                    break;
                default:
                    error("unknown compound assignment operator");
                }

                switch (field_type) {
                case TYPE_F64:
                    emit("    movsd   QWORD PTR [rbp-%d], xmm0", addr_offset);
                    break;
                case TYPE_F32:
                    emit("    movss   DWORD PTR [rbp-%d], xmm0", addr_offset);
                    break;
                case TYPE_I8:
                case TYPE_CHAR:
                case TYPE_UI8:
                    emit("    mov     BYTE PTR [rbp-%d], al", addr_offset);
                    break;
                case TYPE_I16:
                case TYPE_UI16:
                    emit("    mov     WORD PTR [rbp-%d], ax", addr_offset);
                    break;
                default:
                    emit("    mov     DWORD PTR [rbp-%d], eax", addr_offset);
                    break;
                }
            } else {
                /* Simple assignment */
                generate_x86_expression(node->assign.expression, TYPE_I32);
                emit("    push    rax");

                addr_offset = local->offset - field_offset;

                emit("    pop     rax");

                switch (field_type) {
                case TYPE_F64:
                    emit("    movsd   QWORD PTR [rbp-%d], xmm0", addr_offset);
                    break;
                case TYPE_F32:
                    emit("    movss   DWORD PTR [rbp-%d], xmm0", addr_offset);
                    break;
                case TYPE_I8:
                case TYPE_CHAR:
                case TYPE_UI8:
                    emit("    mov     BYTE PTR [rbp-%d], al", addr_offset);
                    break;
                case TYPE_I16:
                case TYPE_UI16:
                    emit("    mov     WORD PTR [rbp-%d], ax", addr_offset);
                    break;
                case TYPE_STR:
                    emit("    mov     QWORD PTR [rbp-%d], rax", addr_offset);
                    break;
                default:
                    emit("    mov     DWORD PTR [rbp-%d], eax", addr_offset);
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
                int operands_are_float = is_float_type(operand_type);
                int operands_are_i64 = (operand_type == TYPE_I64);

                /* Load current value of the variable */
                emit_x86_load_local(local, operand_type);

                if (operands_are_float) {
                    emit("    sub     rsp, 8");
                    if (operand_type == TYPE_F32) {
                        emit("    movss   DWORD PTR [rsp], xmm0");
                    } else {
                        emit("    movsd   QWORD PTR [rsp], xmm0");
                    }
                } else {
                    emit("    push    rax");
                }

                /* Evaluate the right-hand side */
                generate_x86_expression(node->assign.expression, operand_type);

                if (operands_are_float) {
                    if (operand_type == TYPE_F32) {
                        emit("    movss   xmm1, xmm0");
                        emit("    movss   xmm0, DWORD PTR [rsp]");
                    } else {
                        emit("    movsd   xmm1, xmm0");
                        emit("    movsd   xmm0, QWORD PTR [rsp]");
                    }
                    emit("    add     rsp, 8");
                } else {
                    if (operands_are_i64) {
                        emit("    mov     rcx, rax");
                    } else {
                        emit("    mov     ecx, eax");
                    }
                    emit("    pop     rax");
                }

                /* Perform the operation */
                if (operands_are_i64) {
                    switch (node->assign.op) {
                    case TOK_PLUS_ASSIGN: emit("    add     rax, rcx"); break;
                    case TOK_MINUS_ASSIGN: emit("    sub     rax, rcx"); break;
                    case TOK_STAR_ASSIGN: emit("    imul    rax, rcx"); break;
                    case TOK_SLASH_ASSIGN: emit("    cqo"); emit("    idiv    rcx"); break;
                    default: error("unknown compound assignment operator");
                    }
                } else if (operands_are_float) {
                    switch (node->assign.op) {
                    case TOK_PLUS_ASSIGN:
                        emit(operand_type == TYPE_F32 ? "    addss   xmm0, xmm1"
                                                       : "    addsd   xmm0, xmm1");
                        break;
                    case TOK_MINUS_ASSIGN:
                        emit(operand_type == TYPE_F32 ? "    subss   xmm0, xmm1"
                                                       : "    subsd   xmm0, xmm1");
                        break;
                    case TOK_STAR_ASSIGN:
                        emit(operand_type == TYPE_F32 ? "    mulss   xmm0, xmm1"
                                                       : "    mulsd   xmm0, xmm1");
                        break;
                    case TOK_SLASH_ASSIGN:
                        emit(operand_type == TYPE_F32 ? "    divss   xmm0, xmm1"
                                                       : "    divsd   xmm0, xmm1");
                        break;
                    default: error("unknown compound assignment operator");
                    }
                } else {
                    switch (node->assign.op) {
                    case TOK_PLUS_ASSIGN: emit("    add     eax, ecx"); break;
                    case TOK_MINUS_ASSIGN: emit("    sub     eax, ecx"); break;
                    case TOK_STAR_ASSIGN: emit("    imul    eax, ecx"); break;
                    case TOK_SLASH_ASSIGN: emit("    cdq"); emit("    idiv    ecx"); break;
                    default: error("unknown compound assignment operator");
                    }
                }

                emit_x86_store_local(local);
            } else {
                generate_x86_expression(node->assign.expression, local->type);
                emit_x86_store_local(local);
            }
        }
        break;
    }

    case NODE_DEREF_ASSIGN: {
        /* *ptr = expr; evaluate expr, save, evaluate ptr, store */
        struct Local *local = NULL;
        Type store_type = TYPE_I32;
        if (node->deref_assign.target->type == NODE_IDENTIFIER) {
            local = find_local(node->deref_assign.target->identifier.name);
            if (local && local->pointer_depth == 1) {
                store_type = local->type;
            }
        }
        generate_x86_expression(node->deref_assign.expression, store_type);
        if (is_float_type(store_type)) {
            if (store_type == TYPE_F64) {
                emit("    sub     rsp, 8");
                emit("    movsd   QWORD PTR [rsp], xmm0");
            } else {
                emit("    sub     rsp, 4");
                emit("    movss   DWORD PTR [rsp], xmm0");
            }
        } else {
            emit("    push    rax");
        }
        generate_x86_expression(node->deref_assign.target, TYPE_I32);
        if (is_float_type(store_type)) {
            if (store_type == TYPE_F64) {
                emit("    movsd   xmm0, QWORD PTR [rsp]");
                emit("    add     rsp, 8");
            } else {
                emit("    movss   xmm0, DWORD PTR [rsp]");
                emit("    add     rsp, 4");
            }
        } else {
            emit("    pop     rcx");
        }
        if (local && local->pointer_depth == 1) {
            switch (local->type) {
            case TYPE_I8:
            case TYPE_CHAR:
            case TYPE_BOOL:
                emit("    mov     BYTE PTR [rax], cl");
                break;
            case TYPE_UI8:
                emit("    mov     BYTE PTR [rax], cl");
                break;
            case TYPE_I16:
                emit("    mov     WORD PTR [rax], cx");
                break;
            case TYPE_UI16:
                emit("    mov     WORD PTR [rax], cx");
                break;
            case TYPE_F64:
                emit("    movsd   QWORD PTR [rax], xmm0");
                break;
            case TYPE_F32:
                emit("    movss   DWORD PTR [rax], xmm0");
                break;
            case TYPE_STR:
            case TYPE_I64:
                emit("    mov     QWORD PTR [rax], rcx");
                break;
            default:
                emit("    mov     DWORD PTR [rax], ecx");
                break;
            }
        } else {
            emit("    mov     DWORD PTR [rax], ecx");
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
            emit_x86_element_address(node->index_assign.name,
                                     node->index_assign.index, node->line,
                                     "rdx", &const_index);
            emit_x86_load_element(elem_type, local->pointer_depth);
            emit("    push    rdx");
            if (is_float) {
                emit("    sub     rsp, 8");
                if (elem_type == TYPE_F32) {
                    emit("    movss   DWORD PTR [rsp], xmm0");
                }
                else {
                    emit("    movsd   QWORD PTR [rsp], xmm0");
                }
            }
            else {
                emit("    push    rax");
            }
            generate_x86_expression(node->index_assign.expression, elem_type);
            if (is_float) {
                if (elem_type == TYPE_F32) {
                    emit("    movss   xmm1, xmm0");
                    emit("    movss   xmm0, DWORD PTR [rsp]");
                }
                else {
                    emit("    movsd   xmm1, xmm0");
                    emit("    movsd   xmm0, QWORD PTR [rsp]");
                }
                emit("    add     rsp, 8");
            }
            else {
                if (is_i64) {
                    emit("    mov     rcx, rax");
                }
                else {
                    emit("    mov     ecx, eax");
                }
                emit("    pop     rax");
            }
            if (is_float) {
                switch (node->index_assign.op) {
                case TOK_PLUS_ASSIGN:
                    emit(elem_type == TYPE_F32 ? "    addss   xmm0, xmm1"
                                               : "    addsd   xmm0, xmm1");
                    break;
                case TOK_MINUS_ASSIGN:
                    emit(elem_type == TYPE_F32 ? "    subss   xmm0, xmm1"
                                               : "    subsd   xmm0, xmm1");
                    break;
                case TOK_STAR_ASSIGN:
                    emit(elem_type == TYPE_F32 ? "    mulss   xmm0, xmm1"
                                               : "    mulsd   xmm0, xmm1");
                    break;
                case TOK_SLASH_ASSIGN:
                    emit(elem_type == TYPE_F32 ? "    divss   xmm0, xmm1"
                                               : "    divsd   xmm0, xmm1");
                    break;
                default: error("unknown compound assignment operator");
                }
            }
            else if (is_i64) {
                switch (node->index_assign.op) {
                case TOK_PLUS_ASSIGN: emit("    add     rax, rcx"); break;
                case TOK_MINUS_ASSIGN: emit("    sub     rax, rcx"); break;
                case TOK_STAR_ASSIGN: emit("    imul    rax, rcx"); break;
                case TOK_SLASH_ASSIGN: emit("    cqo"); emit("    idiv    rcx"); break;
                default: error("unknown compound assignment operator");
                }
            }
            else {
                switch (node->index_assign.op) {
                case TOK_PLUS_ASSIGN: emit("    add     eax, ecx"); break;
                case TOK_MINUS_ASSIGN: emit("    sub     eax, ecx"); break;
                case TOK_STAR_ASSIGN: emit("    imul    eax, ecx"); break;
                case TOK_SLASH_ASSIGN: emit("    cdq"); emit("    idiv    ecx"); break;
                default: error("unknown compound assignment operator");
                }
            }
            emit("    pop     rdx");
        }
        else {
            generate_x86_expression(node->index_assign.expression, elem_type);
            if (is_float) {
                emit("    sub     rsp, 8");
                if (elem_type == TYPE_F32) {
                    emit("    movss   DWORD PTR [rsp], xmm0");
                }
                else {
                    emit("    movsd   QWORD PTR [rsp], xmm0");
                }
            }
            else {
                emit("    push    rax");
            }
            emit_x86_element_address(node->index_assign.name,
                                     node->index_assign.index, node->line,
                                     "rdx", &const_index);
            if (is_float) {
                if (elem_type == TYPE_F32) {
                    emit("    movss   xmm0, DWORD PTR [rsp]");
                }
                else {
                    emit("    movsd   xmm0, QWORD PTR [rsp]");
                }
                emit("    add     rsp, 8");
            }
            else {
                emit("    pop     rax");
            }
        }
        emit_x86_store_element(elem_type, local->pointer_depth);
        break;
    }

    case NODE_IF: {
        /*
         * If the condition is zero, jump to the else branch (or past the
         * whole statement when there is no else).
         */
        int else_label = new_label();
        int end_label = new_label();

        generate_x86_expression(node->if_statement.condition, TYPE_I32);
        emit("    test    eax, eax");
        emit("    je      .L%d",
             node->if_statement.else_body ? else_label : end_label);

        for (i = 0; i < node->if_statement.then_body->block.count; i++) {
            generate_x86_statement(
                node->if_statement.then_body->block.statements[i]);
        }

        if (node->if_statement.else_body) {
            emit("    jmp     .L%d", end_label);
            emit(".L%d:", else_label);
            if (node->if_statement.else_body->type == NODE_BLOCK) {
                for (i = 0; i < node->if_statement.else_body->block.count; i++) {
                    generate_x86_statement(
                        node->if_statement.else_body->block.statements[i]);
                }
            } else {
                /* elif chain: else_body is a nested NODE_IF */
                generate_x86_statement(node->if_statement.else_body);
            }
        }

        emit(".L%d:", end_label);
        break;
    }

    /*
     * --- while loop (x86-64) ---
     *
     * Label pattern: start label, test, exit label, body, jump back.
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
        generate_x86_expression(node->while_statement.condition, TYPE_I32);
        emit("    test    eax, eax");
        emit("    je      .L%d", end_label);

        for (i = 0; i < node->while_statement.body->block.count; i++) {
            generate_x86_statement(
                node->while_statement.body->block.statements[i]);
        }

        emit("    jmp     .L%d", start_label);
        emit(".L%d:", end_label);

        break_label = saved_break;
        continue_label = saved_continue;
        in_loop = saved_in_loop;
        break;
    }

    /*
     * --- for loop (x86-64) ---
     *
     * Emit the initializer once, then: condition → body → update → jump back.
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

        generate_x86_statement(node->for_statement.initializer);

        emit(".L%d:", start_label);
        generate_x86_expression(node->for_statement.condition, TYPE_I32);
        emit("    test    eax, eax");
        emit("    je      .L%d", end_label);

        for (i = 0; i < node->for_statement.body->block.count; i++) {
            generate_x86_statement(
                node->for_statement.body->block.statements[i]);
        }

        emit(".L%d:", update_label);
        generate_x86_statement(node->for_statement.update);
        emit("    jmp     .L%d", start_label);
        emit(".L%d:", end_label);

        break_label = saved_break;
        continue_label = saved_continue;
        in_loop = saved_in_loop;
        break;
    }

    case NODE_EXPRESSION_STATEMENT:
        generate_x86_expression(node->expression_statement.expression,
                                TYPE_I32);
        break;

    case NODE_BLOCK:
        for (i = 0; i < node->block.count; i++) {
            generate_x86_statement(node->block.statements[i]);
        }
        break;

    default:
        error_at(node->line, "unexpected statement type");
    }
}

/*
 * Emit a complete function: label, prologue, body, and epilogue.
 *
 * Integer parameters use rdi/rsi/... (or their 16/8-bit forms for i16 and
 * char); double parameters use xmm0... . Narrow locals still get a 4-byte
 * stack slot, while f64 locals get an 8-byte slot.
 */
static void generate_x86_function(struct ASTNode *function) {
    const char *integer_64[] =
        {"rdi", "rsi", "rdx", "rcx", "r8", "r9"};
    const char *integer_32[] =
        {"edi", "esi", "edx", "ecx", "r8d", "r9d"};
    const char *integer_16[] =
        {"di", "si", "dx", "cx", "r8w", "r9w"};
    const char *integer_8[] =
        {"dil", "sil", "dl", "cl", "r8b", "r9b"};
    int total_frame = prepare_frame(function);
    int integer_index = 0;
    int float_index = 0;
    int i;

    current_return_type = function->function.return_type;

    emit("");
    emit("    .globl  %s", platform_symbol(function->function.name));
    if (target_object_format == DRIFT_FORMAT_ELF) {
        emit("    .type   %s, @function",
             platform_symbol(function->function.name));
    }
    emit("%s:", platform_symbol(function->function.name));
    emit("    push    rbp");
    emit("    mov     rbp, rsp");

    if (total_frame > 0) {
        emit("    sub     rsp, %d", total_frame);
    }

    for (i = 0; i < function->function.parameter_count; i++) {
        Type type = function->function.parameter_types[i];

        if (is_float_type(type)) {
            if (float_index < 8) {
                if (type == TYPE_F32) {
                    emit("    movss   DWORD PTR [rbp-%d], xmm%d",
                         locals[i].offset, float_index);
                } else {
                    emit("    movsd   QWORD PTR [rbp-%d], xmm%d",
                         locals[i].offset, float_index);
                }
                float_index++;
            }
        } else if (integer_index < 6) {
            switch (type) {
            case TYPE_I16:
                emit("    mov     WORD PTR [rbp-%d], %s",
                     locals[i].offset, integer_16[integer_index]);
                break;
            case TYPE_CHAR:
                emit("    mov     BYTE PTR [rbp-%d], %s",
                     locals[i].offset, integer_8[integer_index]);
                break;
            case TYPE_I64:
                emit("    mov     QWORD PTR [rbp-%d], %s",
                     locals[i].offset, integer_64[integer_index]);
                break;
            case TYPE_STR:
                emit("    mov     QWORD PTR [rbp-%d], %s",
                     locals[i].offset, integer_64[integer_index]);
                break;
            default:
                if (locals[i].pointer_depth > 0) {
                    emit("    mov     QWORD PTR [rbp-%d], %s",
                         locals[i].offset, integer_64[integer_index]);
                } else {
                    emit("    mov     DWORD PTR [rbp-%d], %s",
                         locals[i].offset, integer_32[integer_index]);
                }
                break;
            }
            integer_index++;
        }
    }

    for (i = 0; i < function->function.body->block.count; i++) {
        generate_x86_statement(function->function.body->block.statements[i]);
    }

    /* Run deferred cleanups in LIFO order before the implicit return. */
    {
        int j;
        for (j = defer_count_get() - 1; j >= 0; j--) {
            struct ASTNode *defer_body = defer_get(j);
            if (defer_body && defer_body->type == NODE_BLOCK) {
                int k;
                for (k = 0; k < defer_body->block.count; k++) {
                    generate_x86_statement(defer_body->block.statements[k]);
                }
            }
        }
    }

    /* Functions without a return statement return 0. */
    emit("    xor     eax, eax");
    if (is_float_type(current_return_type)) {
        emit("    pxor    xmm0, xmm0");
    }
    emit("    leave");
    emit("    ret");

    free_locals();
}

void generate_x86_program(struct ASTNode *program) {
    int i;

    float_literal_count = 0;
    emit("    .intel_syntax noprefix");
    emit("    .text");

    for (i = 0; i < program->program.function_count; i++) {
        struct ASTNode *function = program->program.functions[i];
        if (function->type == NODE_STRUCT_DECL ||
            function->type == NODE_ENUM_DECL ||
            !function->function.body) {
            continue;
        }
        generate_x86_function(function);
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
