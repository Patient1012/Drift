/*
 * analysis.c - compile-time ownership and lifetime checks.
 *
 * This pass walks the parsed AST before code generation. It enforces a
 * small, explicit ownership model for Drift's heap allocations and pointer
 * borrows. It is intentionally simpler than Rust: no lifetimes annotations,
 * no borrow checker for general aliasing, only direct, provable diagnostics.
 */

#include "drift.h"
#include <string.h>

typedef enum {
    STATE_NONE = 0,
    STATE_OWNED,
    STATE_MOVED,
    STATE_FREED
} OwnerState;

typedef struct {
    char name[MAX_NAME];
    Type type;
    int pointer_depth;
    int is_heap;
    int is_nullable; /* 1 when this variable may hold NULL */
    int is_const;
    int array_length;
    int is_param;
    OwnerState state;
    int decl_line;
    int moved_line;
    int freed_line;
} VarState;

typedef struct {
    VarState *items;
    int count;
    int capacity;
} Scope;

typedef struct {
    Scope *scopes;
    int scope_count;
    int scope_capacity;
    struct ASTNode *current_function;
    int loop_depth; /* >0 when inside a loop; break/continue require this */
} Analyzer;

static void push_scope(Analyzer *a) {
    if (a->scope_count >= a->scope_capacity) {
        int new_cap = a->scope_capacity ? a->scope_capacity * 2 : 8;
        Scope *grown = (Scope *)realloc(a->scopes, (size_t)new_cap * sizeof(Scope));
        if (!grown) {
            error("out of memory");
        }
        a->scopes = grown;
        a->scope_capacity = new_cap;
    }
    a->scopes[a->scope_count].items = NULL;
    a->scopes[a->scope_count].count = 0;
    a->scopes[a->scope_count].capacity = 0;
    a->scope_count++;
}

static void pop_scope(Analyzer *a) {
    Scope *s;
    int i;
    if (a->scope_count <= 0) {
        return;
    }
    s = &a->scopes[a->scope_count - 1];
    for (i = 0; i < s->count; i++) {
        if (s->items[i].is_heap && s->items[i].state == STATE_OWNED) {
            /* Leak is reported as an error to keep memory management explicit. */
            error_at(s->items[i].decl_line,
                     "heap-owned variable '%s' goes out of scope without free or move",
                     s->items[i].name);
        }
    }
    free(s->items);
    s->items = NULL;
    s->count = 0;
    s->capacity = 0;
    a->scope_count--;
}

static VarState *lookup(Analyzer *a, const char *name) {
    int i;
    int j;
    for (i = a->scope_count - 1; i >= 0; i--) {
        Scope *s = &a->scopes[i];
        for (j = s->count - 1; j >= 0; j--) {
            if (strcmp(s->items[j].name, name) == 0) {
                return &s->items[j];
            }
        }
    }
    return NULL;
}

static VarState *declare_var(Analyzer *a, const char *name, Type type,
                             int pointer_depth, int is_heap, int is_nullable,
                             int line, int is_param, int is_const) {
    Scope *s;
    VarState *v;
    if (a->scope_count == 0) {
        push_scope(a);
    }
    s = &a->scopes[a->scope_count - 1];
    if (s->count >= s->capacity) {
        int new_cap = s->capacity ? s->capacity * 2 : 8;
        VarState *grown = (VarState *)realloc(s->items,
                                               (size_t)new_cap * sizeof(VarState));
        if (!grown) {
            error("out of memory");
        }
        s->items = grown;
        s->capacity = new_cap;
    }
    v = &s->items[s->count++];
    memset(v, 0, sizeof(*v));
    strncpy(v->name, name, MAX_NAME - 1);
    v->name[MAX_NAME - 1] = '\0';
    v->type = type;
    v->pointer_depth = pointer_depth;
    v->is_heap = is_heap;
    v->is_nullable = is_nullable;
    v->is_const = is_const;
    v->is_param = is_param;
    v->decl_line = line;
    v->state = is_heap ? STATE_OWNED : STATE_NONE;
    return v;
}

static void analyze_expr(Analyzer *a, struct ASTNode *node);

static int is_move_call(struct ASTNode *node) {
    return node && node->type == NODE_CALL &&
           strcmp(node->call.name, "move") == 0 &&
           node->call.argument_count == 1;
}

static int is_free_call(struct ASTNode *node) {
    return node && node->type == NODE_CALL &&
           strcmp(node->call.name, "free") == 0;
}

/* Returns 1 when the expression is definitely or possibly NULL: the null
 * literal itself, or a variable of nullable pointer type. Used to reject
 * dereferences and stores through possibly-null pointers. */
static int expr_may_be_null(Analyzer *a, struct ASTNode *expr) {
    if (!expr) {
        return 0;
    }
    if (expr->type == NODE_NULL) {
        return 1;
    }
    if (expr->type == NODE_IDENTIFIER) {
        VarState *v = lookup(a, expr->identifier.name);
        if (v && v->is_nullable) {
            return 1;
        }
    }
    return 0;
}

static void check_use(Analyzer *a, struct ASTNode *node, const char *name) {
    VarState *v = lookup(a, name);
    if (!v) {
        return;
    }
    if (v->is_heap && v->state == STATE_MOVED) {
        error_at(node->line, "use of moved value '%s'", name);
    }
    if (v->is_heap && v->state == STATE_FREED) {
        error_at(node->line, "use after free of '%s'", name);
    }
}

static void analyze_move_call(Analyzer *a, struct ASTNode *node) {
    struct ASTNode *arg;
    VarState *v;
    if (node->call.argument_count != 1) {
        error_at(node->line, "move() expects exactly one argument");
    }
    arg = node->call.arguments[0];
    if (arg->type != NODE_IDENTIFIER) {
        error_at(node->line, "move() argument must be a variable name");
    }
    v = lookup(a, arg->identifier.name);
    if (!v) {
        error_at(node->line, "undefined variable '%s'", arg->identifier.name);
    }
    if (!v->is_heap) {
        error_at(node->line, "cannot move non-owning value '%s'", v->name);
    }
    if (v->state == STATE_MOVED) {
        error_at(node->line, "use of moved value '%s'", v->name);
    }
    if (v->state == STATE_FREED) {
        error_at(node->line, "use after free of '%s'", v->name);
    }
    v->state = STATE_MOVED;
    v->moved_line = node->line;
}

static void analyze_free_call(Analyzer *a, struct ASTNode *node) {
    struct ASTNode *arg;
    VarState *v;
    if (node->call.argument_count != 1) {
        error_at(node->line, "free() expects exactly one argument");
    }
    arg = node->call.arguments[0];
    if (arg->type != NODE_IDENTIFIER) {
        error_at(node->line, "free() argument must be an owning heap variable");
    }
    v = lookup(a, arg->identifier.name);
    if (!v) {
        error_at(node->line, "undefined variable '%s'", arg->identifier.name);
    }
    if (!v->is_heap) {
        error_at(node->line, "cannot free non-owning value '%s'", v->name);
    }
    if (v->state == STATE_FREED) {
        error_at(node->line, "double free of '%s'", v->name);
    }
    if (v->state == STATE_MOVED) {
        error_at(node->line, "cannot free moved value '%s'", v->name);
    }
    v->state = STATE_FREED;
    v->freed_line = node->line;
}

static void analyze_expr(Analyzer *a, struct ASTNode *node) {
    int i;
    if (!node) {
        return;
    }
    switch (node->type) {
    case NODE_IDENTIFIER:
        check_use(a, node, node->identifier.name);
        break;
    case NODE_BINARY:
        analyze_expr(a, node->binary.left);
        analyze_expr(a, node->binary.right);
        break;
    case NODE_ADDR:
        /* taking address of a local is allowed; borrow is non-owning */
        if (node->unary.operand && node->unary.operand->type == NODE_IDENTIFIER) {
            check_use(a, node, node->unary.operand->identifier.name);
        } else {
            analyze_expr(a, node->unary.operand);
        }
        break;
    case NODE_DEREF:
        analyze_expr(a, node->unary.operand);
        /* Dereferencing a possibly-null pointer is unsafe. */
        if (expr_may_be_null(a, node->unary.operand)) {
            error_at(node->line,
                     "cannot dereference possibly-null pointer; check for null first");
        }
        break;
    case NODE_ARRAY_INIT:
        for (i = 0; i < node->array_init.count; i++) {
            analyze_expr(a, node->array_init.elements[i]);
        }
        break;
    case NODE_INDEX:
        analyze_expr(a, node->index.base);
        analyze_expr(a, node->index.index);
        break;
    case NODE_CALL:
        if (is_move_call(node)) {
            analyze_move_call(a, node);
            return;
        }
        if (is_free_call(node)) {
            analyze_free_call(a, node);
            return;
        }
        for (i = 0; i < node->call.argument_count; i++) {
            /* passing an owning heap var by value is an ownership transfer attempt */
            struct ASTNode *arg = node->call.arguments[i];
            if (arg->type == NODE_IDENTIFIER) {
                VarState *v = lookup(a, arg->identifier.name);
                if (v && v->is_heap) {
                    if (v->state == STATE_MOVED) {
                        error_at(node->line, "use of moved value '%s'", v->name);
                    }
                    if (v->state == STATE_FREED) {
                        error_at(node->line, "use after free of '%s'", v->name);
                    }
                    error_at(node->line,
                             "cannot implicitly copy heap-owned value '%s'; use move(%s)",
                             v->name, v->name);
                }
            }
            analyze_expr(a, arg);
        }
        break;
    default:
        break;
    }
}

static int expr_is_addr_of_local(Analyzer *a, struct ASTNode *node, const char **name_out) {
    VarState *v;
    if (!node || node->type != NODE_ADDR) {
        return 0;
    }
    if (!node->unary.operand || node->unary.operand->type != NODE_IDENTIFIER) {
        return 0;
    }
    v = lookup(a, node->unary.operand->identifier.name);
    if (v && !v->is_param) {
        if (name_out) {
            *name_out = v->name;
        }
        return 1;
    }
    return 0;
}

static void analyze_stmt(Analyzer *a, struct ASTNode *node) {
    int i;
    if (!node) {
        return;
    }
    switch (node->type) {
    case NODE_VAR_DECL: {
        VarState *v = declare_var(a, node->var_decl.name, node->var_decl.type,
                                  node->var_decl.pointer_depth, node->var_decl.is_heap,
                                  node->var_decl.is_nullable, node->line, 0,
                                  node->var_decl.is_const);
        if (node->var_decl.array_length > 0) {
            v->array_length = node->var_decl.array_length;
        }
        if (node->var_decl.initializer) {
            struct ASTNode *init = node->var_decl.initializer;
            const char *local_name = NULL;
            if (expr_is_addr_of_local(a, init, &local_name)) {
                /* Borrow of local is fine as a pointer value; lifetime is checked on return/escape. */
            }
            if (is_move_call(init)) {
                analyze_move_call(a, init);
                /* moved value transferred into v */
                v->state = v->is_heap ? STATE_OWNED : STATE_NONE;
            } else if (init->type == NODE_IDENTIFIER) {
                VarState *src = lookup(a, init->identifier.name);
                if (src && src->is_heap) {
                    if (src->state == STATE_MOVED) {
                        error_at(node->line, "use of moved value '%s'", src->name);
                    }
                    if (src->state == STATE_FREED) {
                        error_at(node->line, "use after free of '%s'", src->name);
                    }
                    error_at(node->line,
                             "cannot implicitly copy heap-owned value '%s'; use move(%s)",
                             src->name, src->name);
                }
                analyze_expr(a, init);
            } else {
                analyze_expr(a, init);
            }
            /* NULL (or a nullable value) may not initialize a non-nullable pointer. */
            if (expr_may_be_null(a, init) && !v->is_nullable) {
                error_at(node->line,
                         "cannot initialize non-nullable pointer '%s' with NULL",
                         v->name);
            }
        }
        break;
    }
    case NODE_ASSIGN: {
        VarState *v = lookup(a, node->assign.name);
        int is_compound = node->assign.op != TOK_ASSIGN;

        if (v && v->is_const) {
            error_at(node->line, "cannot assign to const variable '%s'",
                     node->assign.name);
        }

        /* A compound assignment reads the variable as well as writing it. */
        if (is_compound && v) {
            check_use(a, node, v->name);
        }

        struct ASTNode *expr = node->assign.expression;
        if (v && v->is_heap && v->state == STATE_OWNED) {
            /* overwriting an owning pointer would leak */
            error_at(node->line,
                     "cannot overwrite owned heap value '%s' without free or move",
                     v->name);
        }
        if (expr && expr->type == NODE_IDENTIFIER) {
            VarState *src = lookup(a, expr->identifier.name);
            if (src && src->is_heap) {
                if (src->state == STATE_MOVED) {
                    error_at(node->line, "use of moved value '%s'", src->name);
                }
                if (src->state == STATE_FREED) {
                    error_at(node->line, "use after free of '%s'", src->name);
                }
                /* assigning heap-owned to non-heap pointer var is a borrow, not ownership transfer */
                if (v && v->is_heap) {
                    error_at(node->line,
                             "cannot implicitly copy heap-owned value '%s'; use move(%s)",
                             src->name, src->name);
                }
            }
        }
        if (is_move_call(expr)) {
            analyze_move_call(a, expr);
            if (v && v->is_heap) {
                v->state = STATE_OWNED;
            }
        } else {
            analyze_expr(a, expr);
            if (v && v->is_heap && !is_move_call(expr)) {
                /* assigning non-move to heap-owned var: treat as (re)owning if it was freed/moved */
                if (v->state != STATE_OWNED) {
                    v->state = STATE_OWNED;
                }
            }
        }
        /* NULL (or a nullable value) may not be assigned to a non-nullable pointer. */
        if (v && !v->is_nullable && expr_may_be_null(a, expr)) {
            error_at(node->line,
                     "cannot assign NULL to non-nullable pointer '%s'",
                     v->name);
        }
        break;
    }
    case NODE_DEREF_ASSIGN:
        analyze_expr(a, node->deref_assign.target);
        analyze_expr(a, node->deref_assign.expression);
        /* Storing through a possibly-null pointer is unsafe. */
        if (expr_may_be_null(a, node->deref_assign.target)) {
            error_at(node->line,
                     "cannot store through possibly-null pointer; check for null first");
        }
        break;
    case NODE_INDEX_ASSIGN: {
        VarState *v = lookup(a, node->index_assign.name);
        struct ASTNode *expr = node->index_assign.expression;
        if (v && v->array_length <= 0) {
            error_at(node->line, "variable '%s' is not an array",
                     node->index_assign.name);
        }
        if (v && v->is_const) {
            error_at(node->line, "cannot assign to const array '%s'",
                     node->index_assign.name);
        }
        if (v && v->is_heap) {
            check_use(a, node, v->name);
        }
        analyze_expr(a, node->index_assign.index);
        if (expr && expr->type == NODE_IDENTIFIER) {
            VarState *src = lookup(a, expr->identifier.name);
            if (src && src->is_heap) {
                if (src->state == STATE_MOVED) {
                    error_at(node->line, "use of moved value '%s'", src->name);
                }
                if (src->state == STATE_FREED) {
                    error_at(node->line, "use after free of '%s'", src->name);
                }
                error_at(node->line,
                         "cannot implicitly copy heap-owned value '%s'; use move(%s)",
                         src->name, src->name);
            }
        }
        analyze_expr(a, expr);
        break;
    }
    case NODE_RETURN: {
        const char *local_name = NULL;
        if (node->return_statement.expression) {
            struct ASTNode *expr = node->return_statement.expression;
            if (expr_is_addr_of_local(a, expr, &local_name)) {
                error_at(node->line,
                         "cannot return address of local variable '%s'",
                         local_name);
            }
            if (expr->type == NODE_IDENTIFIER) {
                VarState *v = lookup(a, expr->identifier.name);
                if (v && v->is_heap) {
                    if (v->state == STATE_MOVED) {
                        error_at(node->line, "use of moved value '%s'", v->name);
                    }
                    if (v->state == STATE_FREED) {
                        error_at(node->line, "use after free of '%s'", v->name);
                    }
                    /* returning transfers ownership out */
                    v->state = STATE_MOVED;
                    v->moved_line = node->line;
                }
                /* plain identifier return: already checked */
            } else if (is_move_call(expr)) {
                analyze_move_call(a, expr);
            } else {
                analyze_expr(a, expr);
            }
        }
        break;
    }
    case NODE_IF:
        analyze_expr(a, node->if_statement.condition);
        push_scope(a);
        analyze_stmt(a, node->if_statement.then_body);
        pop_scope(a);
        if (node->if_statement.else_body) {
            push_scope(a);
            analyze_stmt(a, node->if_statement.else_body);
            pop_scope(a);
        }
        break;
    case NODE_WHILE:
        analyze_expr(a, node->while_statement.condition);
        a->loop_depth++;
        push_scope(a);
        analyze_stmt(a, node->while_statement.body);
        pop_scope(a);
        a->loop_depth--;
        break;
    case NODE_FOR:
        push_scope(a);
        if (node->for_statement.initializer) {
            analyze_stmt(a, node->for_statement.initializer);
        }
        if (node->for_statement.condition) {
            analyze_expr(a, node->for_statement.condition);
        }
        a->loop_depth++;
        if (node->for_statement.body) {
            analyze_stmt(a, node->for_statement.body);
        }
        a->loop_depth--;
        if (node->for_statement.update) {
            analyze_stmt(a, node->for_statement.update);
        }
        pop_scope(a);
        break;
    case NODE_DEFER:
        /* Deferred cleanup bodies are analyzed for correctness.
         * They run when the enclosing scope exits. */
        analyze_stmt(a, node->defer_statement.body);
        break;
    case NODE_BREAK:
        if (a->loop_depth <= 0) {
            error_at(node->line, "break outside of loop");
        }
        break;
    case NODE_CONTINUE:
        if (a->loop_depth <= 0) {
            error_at(node->line, "continue outside of loop");
        }
        break;
    case NODE_BLOCK:
        for (i = 0; i < node->block.count; i++) {
            analyze_stmt(a, node->block.statements[i]);
        }
        break;
    case NODE_EXPRESSION_STATEMENT:
        analyze_expr(a, node->expression_statement.expression);
        break;
    default:
        break;
    }
}

static void analyze_function(struct ASTNode *function) {
    Analyzer a;
    int i;
    memset(&a, 0, sizeof(a));
    a.current_function = function;
    push_scope(&a);
    for (i = 0; i < function->function.parameter_count; i++) {
        declare_var(&a,
                    function->function.parameters[i],
                    function->function.parameter_types[i],
                    function->function.parameter_pointer_depths
                        ? function->function.parameter_pointer_depths[i] : 0,
                    function->function.parameter_is_heap
                        ? function->function.parameter_is_heap[i] : 0,
                    function->function.parameter_is_nullable
                        ? function->function.parameter_is_nullable[i] : 0,
                    function->line,
                    1,  /* is_param */
                    0); /* is_const: parameters are not const */
    }
    if (function->function.body && function->function.body->type == NODE_BLOCK) {
        analyze_stmt(&a, function->function.body);
    } else {
        analyze_stmt(&a, function->function.body);
    }
    /* Pop function scope: allow owned params? no, params are caller-owned unless marked heap. */
    /* For parameters marked heap-owned, we treat as non-owning by default to avoid false positives. */
    /* Adjust: mark heap params as NONE on scope exit check by setting state. */
    {
        Scope *s = &a.scopes[a.scope_count - 1];
        for (i = 0; i < s->count; i++) {
            if (s->items[i].is_param) {
                s->items[i].state = STATE_NONE;
            }
        }
    }
    pop_scope(&a);
    free(a.scopes);
}

void analyze_program(struct ASTNode *program) {
    int i;
    if (!program || program->type != NODE_PROGRAM) {
        return;
    }
    for (i = 0; i < program->program.function_count; i++) {
        if (program->program.functions[i]->type == NODE_STRUCT_DECL ||
            program->program.functions[i]->type == NODE_ENUM_DECL) {
            continue;
        }
        analyze_function(program->program.functions[i]);
    }
}
