/*
 * parser.c - turns tokens into an AST.
 *
 * This is a recursive-descent parser. The expression precedence chain is:
 *
 *     parse_expression     (comparisons: < > == !=)
 *       parse_addition     (+ -)
 *         parse_multiplication (* /)
 *           parse_unary    (-x)
 *             parse_primary (numbers, names, calls, parentheses)
 *
 * Statements handled: return, if/elif/else, while, for, variable
 * declarations, assignments, and expression statements.
 *
 * Part of the Drift compiler, split out of the original monolithic drift.c.
 * See drift.h for the shared declarations.
 *
 * --- Changes for while/for loops ---
 *
 * 1. Added NODE_WHILE and NODE_FOR to the AST (declared in drift.h).
 * 2. Added is_type_token() to recognise type keywords that can start a
 *    declaration.
 * 3. parse_statement() now has branches for TOK_WHILE and TOK_FOR:
 *    - while (cond) { body }
 *    - for ([type] name = init; cond; update) { body }
 *      The type is optional: `for (i = 0; ...)` defaults to i32, while
 *      `for (i32 i = 0; ...)` uses the written type.
 */

#include "drift.h"
#include <string.h>

/* Forward declarations for helpers shared across parse_type_spec and parsing. */
struct ASTNode *parse_expression(void);
static int parse_array_suffix(void);
static struct ASTNode *parse_array_initializer(int length, int line);
static struct ASTNode *parse_index_assignment_tail(const char *name, int line);
static void *grow_array(void *ptr, int *cap, size_t elem_size);

/* ================================================================
 * ERRORS AND MEMORY (definitions)
 * ================================================================ */

static void verror_at(int line, const char *format, va_list args) {
    if (source_path) {
        fprintf(stderr, "%s:%d: error: ", source_path, line);
    } else {
        fprintf(stderr, "drift:%d: error: ", line);
    }
    vfprintf(stderr, format, args);
    fprintf(stderr, "\n");
    if (fatal_cleanup) {
        fatal_cleanup();
    }
    exit(1);
}

/*
 * Report a fatal error at a specific source line.
 */
void error_at(int line, const char *format, ...) {
    va_list args;
    va_start(args, format);
    verror_at(line, format, args);
    va_end(args);
}

/*
 * Report a fatal error at the current line.
 */
void error(const char *format, ...) {
    va_list args;
    va_start(args, format);
    verror_at(current_line, format, args);
    va_end(args);
}

/*
 * Allocate zeroed memory, exiting on failure.
 */
void *allocate(size_t size) {
    void *memory = calloc(1, size);
    if (!memory) {
        fprintf(stderr, "drift: out of memory\n");
        exit(1);
    }
    return memory;
}

/* ================================================================
 * FLOATING-POINT LITERAL POOL
 * ================================================================ */

/*
 * Floating-point literals cannot be encoded as immediate operands, so they
 * are gathered here and emitted once as constants after the functions.
 */
FloatLiteral float_literals[MAX_FLOAT_LITERALS];
int float_literal_count;

StructDef struct_defs[MAX_STRUCTS];
int struct_def_count;

EnumDef enum_defs[MAX_ENUMS];
int enum_def_count;
EnumConstant enum_constants[MAX_ENUM_CONSTANTS];
int enum_constant_count;

int add_float_literal(double value, int is_f32) {
    int i;

    for (i = 0; i < float_literal_count; i++) {
        if (float_literals[i].is_f32 == is_f32 &&
            float_literals[i].value == value) {
            return i;
        }
    }

    if (float_literal_count >= MAX_FLOAT_LITERALS) {
        error("too many floating-point literals");
    }

    float_literals[float_literal_count].value = value;
    float_literals[float_literal_count].is_f32 = is_f32;
    return float_literal_count++;
}

const char *float_label(int index) {
    static char buffer[32];
    snprintf(buffer, sizeof(buffer), ".Lfloat%d", index);
    return buffer;
}

/* ================================================================
 * STRUCT DEFINITION TABLE
 * ================================================================ */

/* Look up a struct definition by name. Returns index, or -1 if not found. */
int find_struct_def(const char *name) {
    int i;
    for (i = 0; i < struct_def_count; i++) {
        if (strcmp(struct_defs[i].name, name) == 0) {
            return i;
        }
    }
    return -1;
}

/* Register a struct definition. Returns its index. */
int add_struct_def(const char *name) {
    StructDef *def;
    if (find_struct_def(name) >= 0) {
        error("redefinition of struct '%s'", name);
    }
    if (struct_def_count >= MAX_STRUCTS) {
        error("too many struct definitions");
    }
    def = &struct_defs[struct_def_count];
    memset(def, 0, sizeof(*def));
    strncpy(def->name, name, MAX_NAME - 1);
    def->name[MAX_NAME - 1] = '\0';
    def->field_count = 0;
    def->total_size = 0;
    return struct_def_count++;
}

/* ================================================================
 * ENUM DEFINITION AND CONSTANT TABLES
 * ================================================================ */

int find_enum_def(const char *name) {
    int i;
    for (i = 0; i < enum_def_count; i++) {
        if (strcmp(enum_defs[i].name, name) == 0) {
            return i;
        }
    }
    return -1;
}

int add_enum_def(const char *name) {
    EnumDef *def;
    if (find_enum_def(name) >= 0) {
        error("redefinition of enum '%s'", name);
    }
    if (enum_def_count >= MAX_ENUMS) {
        error("too many enum definitions");
    }
    def = &enum_defs[enum_def_count];
    memset(def, 0, sizeof(*def));
    strncpy(def->name, name, MAX_NAME - 1);
    def->name[MAX_NAME - 1] = '\0';
    def->constant_count = 0;
    return enum_def_count++;
}

int add_enum_constant(const char *name, int value, int enum_index) {
    EnumDef *def;
    if (find_enum_constant(name, NULL)) {
        error("redefinition of enumerator '%s'", name);
    }
    if (enum_constant_count >= MAX_ENUM_CONSTANTS) {
        error("too many enumerator constants");
    }
    def = &enum_defs[enum_index];
    if (def->constant_count >= MAX_ENUMERATORS) {
        error("too many enumerators in enum '%s'", def->name);
    }

    strncpy(enum_constants[enum_constant_count].name, name, MAX_NAME - 1);
    enum_constants[enum_constant_count].name[MAX_NAME - 1] = '\0';
    enum_constants[enum_constant_count].value = value;
    enum_constant_count++;

    strncpy(def->constants[def->constant_count].name, name, MAX_NAME - 1);
    def->constants[def->constant_count].name[MAX_NAME - 1] = '\0';
    def->constants[def->constant_count].value = value;
    def->constant_count++;
    return value;
}

int find_enum_constant(const char *name, int *value_out) {
    int i;
    for (i = 0; i < enum_constant_count; i++) {
        if (strcmp(enum_constants[i].name, name) == 0) {
            if (value_out) {
                *value_out = enum_constants[i].value;
            }
            return 1;
        }
    }
    return 0;
}

/* ================================================================
 * STRING LITERAL POOL
 * ================================================================ */

/*
 * String literals cannot be emitted as immediates, so they are gathered
 * here and emitted once as null-terminated byte strings in the read-only
 * data section after the functions.
 */
StringLiteral *string_literals;   /* dynamically grown pool */
int string_literal_count;
int string_literal_capacity;

int add_string_literal(const char *value) {
    int i;

    for (i = 0; i < string_literal_count; i++) {
        if (strcmp(string_literals[i].value, value) == 0) {
            return i;
        }
    }

    if (string_literal_count >= string_literal_capacity) {
        int new_cap = string_literal_capacity ? string_literal_capacity * 2 : 16;
        StringLiteral *grown = (StringLiteral *)realloc(
            string_literals,
            (size_t)new_cap * sizeof(StringLiteral));
        if (!grown) {
            error("out of memory");
        }
        string_literals = grown;
        string_literal_capacity = new_cap;
    }

    {
        size_t vlen = strlen(value) + 1;
        char *vcopy = (char *)malloc(vlen);
        if (!vcopy) {
            error("out of memory");
        }
        memcpy(vcopy, value, vlen);
        string_literals[string_literal_count].value = vcopy;
    }
    return string_literal_count++;
}

const char *string_label(int index) {
    static char buffer[32];
    snprintf(buffer, sizeof(buffer), ".Lstr%d", index);
    return buffer;
}

/* ================================================================
 * TYPES
 * ================================================================ */

int is_float_type(Type type) {
    return type == TYPE_F32 || type == TYPE_F64;
}

int type_size(Type type) {
    if (type == TYPE_F64 || type == TYPE_STR || type == TYPE_I64) {
        return 8;
    }
    if (type == TYPE_STRUCT) {
        return 0; /* size depends on the specific struct */
    }
    return 4;
}

int type_desc_size(Type type, int pointer_depth) {
    if (pointer_depth > 0) {
        return 8;
    }
    if (type == TYPE_STRUCT) {
        return 0; /* size resolved via struct_defs[struct_index].total_size */
    }
    return type_size(type);
}

/* Packed byte size of one array element. Scalars keep their narrow widths
 * here, unlike scalar locals which use 4-byte slots for simplicity. */
int type_element_size(Type type, int pointer_depth, int struct_index) {
    (void)struct_index;
    if (pointer_depth > 0) {
        return 8;
    }
    switch (type) {
    case TYPE_I8:
    case TYPE_UI8:
    case TYPE_CHAR:
    case TYPE_BOOL:
        return 1;
    case TYPE_I16:
    case TYPE_UI16:
        return 2;
    case TYPE_I32:
    case TYPE_UI32:
    case TYPE_F32:
    case TYPE_ENUM:
        return 4;
    case TYPE_I64:
    case TYPE_F64:
    case TYPE_STR:
        return 8;
    case TYPE_STRUCT:
        error("struct arrays are not supported");
        return 0;
    default:
        error("invalid array element type");
        return 0;
    }
}

int is_pointer_like(int pointer_depth, int is_heap) {
    (void)is_heap;
    return pointer_depth > 0;
}

const char *type_name(Type type) {
    switch (type) {
    case TYPE_VOID: return "void";
    case TYPE_I8:   return "i8";
    case TYPE_I32:  return "i32";
    case TYPE_UI8:  return "ui8";
    case TYPE_UI32: return "ui32";
    case TYPE_I16:  return "i16";
    case TYPE_I64:  return "i64";
    case TYPE_UI16: return "ui16";
    case TYPE_CHAR: return "char";
    case TYPE_BOOL: return "bool";
    case TYPE_STR:  return "str";
    case TYPE_F32:  return "f32";
    case TYPE_F64:  return "f64";
    case TYPE_STRUCT: return "struct";
    case TYPE_ENUM:  return "enum";
    }
    return "unknown type";
}

/*
 * Return true when the token is one of the type keywords that can start a
 * declaration. Used by the for-loop parser to decide whether the initializer
 * is typed (`for (i32 i = 0; ...)`) or untyped (`for (i = 0; ...)`).
 */
int is_type_token(DriftTokenType type) {
    return type == TOK_I8 || type == TOK_I16 || type == TOK_I32 ||
           type == TOK_UI8 || type == TOK_UI16 || type == TOK_UI32 ||
           type == TOK_I64 || type == TOK_F32 || type == TOK_F64 ||
           type == TOK_CHAR || type == TOK_BOOL || type == TOK_STR ||
           type == TOK_ENUM;
}

/*
 * Return true when the token is a compound assignment operator (+=, -=, *=, /=).
 */
int is_compound_assign_op(DriftTokenType type) {
    return type == TOK_PLUS_ASSIGN || type == TOK_MINUS_ASSIGN ||
           type == TOK_STAR_ASSIGN || type == TOK_SLASH_ASSIGN;
}

/*
 * Read a type keyword and advance past it. Only the types implemented by
 * both backends are accepted; the others are reported as future work.
 */
Type parse_type(void) {
    TypeSpec spec = parse_type_spec();
    return spec.base;
}

/*
 * Evaluate an integer constant expression (literals, enum constants, and
 * + - * /). Returns 1 when constant and sets *value_out; returns 0 when the
 * expression depends on a runtime value. Division by zero is always an error.
 */
static int eval_int_expr(struct ASTNode *node, int *value_out) {
    int left, right;

    if (!node) {
        return 0;
    }
    switch (node->type) {
    case NODE_NUMBER:
        *value_out = node->number.value;
        return 1;
    case NODE_IDENTIFIER:
        return find_enum_constant(node->identifier.name, value_out);
    case NODE_BINARY:
        if (!eval_int_expr(node->binary.left, &left)) {
            return 0;
        }
        if (!eval_int_expr(node->binary.right, &right)) {
            return 0;
        }
        switch (node->binary.op) {
        case TOK_PLUS:  *value_out = left + right; return 1;
        case TOK_MINUS: *value_out = left - right; return 1;
        case TOK_STAR:  *value_out = left * right; return 1;
        case TOK_SLASH:
            if (right == 0) {
                error_at(node->line, "division by zero in constant expression");
            }
            *value_out = left / right;
            return 1;
        default:
            return 0;
        }
    default:
        return 0;
    }
}

int eval_int_const_expr(struct ASTNode *node, int *value_out) {
    return eval_int_expr(node, value_out);
}

/* Parse the optional [CONSTANT] suffix on a type. Returns 0 when absent. */
static int parse_array_suffix(void) {
    struct ASTNode *size_node;
    int length;

    if (token.type != TOK_LBRACKET) {
        return 0;
    }
    next_token();
    size_node = parse_expression();
    expect(TOK_RBRACKET);
    if (!eval_int_const_expr(size_node, &length)) {
        error_at(size_node->line, "array size must be a constant expression");
    }
    if (length <= 0) {
        error_at(size_node->line, "array size must be positive");
    }
    if (token.type == TOK_LBRACKET) {
        error("multi-dimensional arrays are not supported");
    }
    return length;
}

/* Parse { expr, expr, ... } into a NODE_ARRAY_INIT. */
static struct ASTNode *parse_array_initializer(int length, int line) {
    struct ASTNode *node = new_node(NODE_ARRAY_INIT);
    node->line = line;
    expect(TOK_LBRACE);
    if (token.type != TOK_RBRACE) {
        for (;;) {
            if (node->array_init.count >= length) {
                error_at(line, "too many initializers for array of length %d", length);
            }
            if (node->array_init.count >= node->array_init.capacity) {
                node->array_init.elements = (struct ASTNode **)grow_array(
                    node->array_init.elements, &node->array_init.capacity,
                    sizeof(struct ASTNode *));
            }
            node->array_init.elements[node->array_init.count++] = parse_expression();
            if (token.type == TOK_COMMA) {
                next_token();
                if (token.type == TOK_RBRACE) {
                    break; /* allow a trailing comma */
                }
            }
            else {
                break;
            }
        }
    }
    expect(TOK_RBRACE);
    return node;
}

/* Parse `[index] op= expr` following an identifier. */
static struct ASTNode *parse_index_assignment_tail(const char *name, int line) {
    struct ASTNode *node = new_node(NODE_INDEX_ASSIGN);
    node->line = line;
    strcpy(node->index_assign.name, name);
    next_token(); /* '[' */
    node->index_assign.index = parse_expression();
    expect(TOK_RBRACKET);
    if (token.type != TOK_ASSIGN && !is_compound_assign_op(token.type)) {
        error("expected assignment operator after array index");
    }
    node->index_assign.op = token.type;
    next_token();
    node->index_assign.expression = parse_expression();
    return node;
}

TypeSpec parse_type_spec(void) {
    TypeSpec spec;
    spec.base = TYPE_I32;
    spec.pointer_depth = 0;
    spec.is_heap = 0;
    spec.is_nullable = 0;
    spec.struct_index = 0;
    spec.enum_index = 0;
    spec.array_length = 0;

    switch (token.type) {
    case TOK_I8:   spec.base = TYPE_I8; break;
    case TOK_I32:  spec.base = TYPE_I32; break;
    case TOK_I16:  spec.base = TYPE_I16; break;
    case TOK_UI8:  spec.base = TYPE_UI8; break;
    case TOK_UI32: spec.base = TYPE_UI32; break;
    case TOK_UI16: spec.base = TYPE_UI16; break;
    case TOK_CHAR: spec.base = TYPE_CHAR; break;
    case TOK_BOOL: spec.base = TYPE_BOOL; break;
    case TOK_F32:  spec.base = TYPE_F32; break;
    case TOK_F64:  spec.base = TYPE_F64; break;
    case TOK_I64:
        spec.base = TYPE_I64;
        break;
    case TOK_STR:
        spec.base = TYPE_STR;
        break;
    case TOK_STRUCT: {
        next_token();
        if (token.type != TOK_IDENT) {
            error("expected struct name after 'struct'");
        }
        spec.base = TYPE_STRUCT;
        spec.struct_index = find_struct_def(token.name);
        if (spec.struct_index < 0) {
            error("undefined struct '%s'", token.name);
        }
        break;
    }
    case TOK_ENUM: {
        next_token();
        if (token.type != TOK_IDENT) {
            error("expected enum name after 'enum'");
        }
        spec.base = TYPE_ENUM;
        spec.enum_index = find_enum_def(token.name);
        if (spec.enum_index < 0) {
            error("undefined enum '%s'", token.name);
        }
        break;
    }
    default:
        error("expected a type but found '%s'", token.name);
        break;
    }

    next_token();

    /* Heap-owned marker: i32! */
    if (token.type == TOK_BANG) {
        spec.is_heap = 1;
        spec.pointer_depth = 1; /* heap-owned scalar is represented as a pointer */
        next_token();
    }

    /* Pointer declarators: i32* p, i32** p */
    while (token.type == TOK_STAR) {
        spec.pointer_depth++;
        next_token();
    }

    /* Nullable marker: i32*? or i32? — the value may be NULL. */
    if (token.type == TOK_QUESTION) {
        spec.is_nullable = 1;
        next_token();
    }

    /* Fixed-size stack array suffix: i32[4] */
    if (token.type == TOK_LBRACKET) {
        spec.array_length = parse_array_suffix();
        if (spec.is_heap || token.type == TOK_BANG) {
            error("heap arrays are not supported");
        }
    }

    return spec;
}

/* ================================================================
 * AST CONSTRUCTION
 * ================================================================ */

/*
 * Create an empty node of the given type. allocate() zeroes the memory, so
 * pointer fields start as NULL and count fields start as 0. The parser fills
 * in only the union member that belongs to this node type.
 */
struct ASTNode *new_node(NodeType type) {
    struct ASTNode *node = allocate(sizeof(struct ASTNode));
    node->type = type;
    node->line = token.line;

    /* Initialize dynamically grown arrays with initial capacity. */
    switch (type) {
    case NODE_FUNCTION:
        node->function.parameters = (char **)allocate(
            INITIAL_PARAMETER_CAPACITY * sizeof(char *));
        node->function.parameter_types = (Type *)allocate(
            INITIAL_PARAMETER_CAPACITY * sizeof(Type));
        node->function.parameter_pointer_depths = (int *)allocate(
            INITIAL_PARAMETER_CAPACITY * sizeof(int));
        node->function.parameter_is_heap = (int *)allocate(
            INITIAL_PARAMETER_CAPACITY * sizeof(int));
        node->function.parameter_is_nullable = (int *)allocate(
            INITIAL_PARAMETER_CAPACITY * sizeof(int));
        node->function.parameter_count = 0;
        node->function.parameter_capacity = INITIAL_PARAMETER_CAPACITY;
        node->function.return_pointer_depth = 0;
        node->function.return_is_heap = 0;
        node->function.return_is_nullable = 0;
        break;
    case NODE_BLOCK:
        node->block.statements = (struct ASTNode **)allocate(
            INITIAL_STATEMENT_CAPACITY * sizeof(struct ASTNode *));
        node->block.count = 0;
        node->block.capacity = INITIAL_STATEMENT_CAPACITY;
        break;
    case NODE_CALL:
        node->call.arguments = (struct ASTNode **)allocate(
            INITIAL_ARGUMENT_CAPACITY * sizeof(struct ASTNode *));
        node->call.argument_count = 0;
        node->call.argument_capacity = INITIAL_ARGUMENT_CAPACITY;
        break;
    case NODE_ARRAY_INIT:
        node->array_init.elements = (struct ASTNode **)allocate(
            INITIAL_ARRAY_INIT_CAPACITY * sizeof(struct ASTNode *));
        node->array_init.count = 0;
        node->array_init.capacity = INITIAL_ARRAY_INIT_CAPACITY;
        break;
    case NODE_PROGRAM:
        node->program.functions = (struct ASTNode **)allocate(
            INITIAL_FUNCTION_CAPACITY * sizeof(struct ASTNode *));
        node->program.imports = (struct ASTNode **)allocate(
            INITIAL_FUNCTION_CAPACITY * sizeof(struct ASTNode *));
        node->program.function_count = 0;
        node->program.import_count = 0;
        node->program.function_capacity = INITIAL_FUNCTION_CAPACITY;
        node->program.import_capacity = INITIAL_FUNCTION_CAPACITY;
        break;
    default:
        break;
    }

    return node;
}

/* ================================================================
 * PARSER
 *
 * Forward declarations for mutually recursive functions.
 * ================================================================ */

struct ASTNode *parse_expression(void);
struct ASTNode *parse_statement(void);
struct ASTNode *parse_import_statement(void);
struct ASTNode *parse_struct_decl(void);
struct ASTNode *parse_enum_decl(void);
static void grow_call_arguments(struct ASTNode *node);

/* ================================================================
 * EXPRESSION PARSING
 * ================================================================ */

struct ASTNode *parse_primary(void) {
    /* A number is already a complete expression. */
    if (token.type == TOK_NUM) {
        struct ASTNode *node = new_node(NODE_NUMBER);
        node->number.value = token.value;
        next_token();
        return node;
    }

    if (token.type == TOK_FNUM || token.type == TOK_FNUM32) {
        struct ASTNode *node = new_node(NODE_FNUMBER);
        node->float_number.value = token.double_value;
        node->float_number.is_f32 = token.type == TOK_FNUM32;
        next_token();
        return node;
    }

    if (token.type == TOK_CHARLIT) {
        struct ASTNode *node = new_node(NODE_NUMBER);
        node->number.value = token.value;
        next_token();
        return node;
    }

    if (token.type == TOK_TRUE) {
        struct ASTNode *node = new_node(NODE_NUMBER);
        node->number.value = 1;
        next_token();
        return node;
    }

    if (token.type == TOK_FALSE) {
        struct ASTNode *node = new_node(NODE_NUMBER);
        node->number.value = 0;
        next_token();
        return node;
    }

    if (token.type == TOK_NULL) {
        struct ASTNode *node = new_node(NODE_NULL);
        next_token();
        return node;
    }

    if (token.type == TOK_STRING) {
        struct ASTNode *node = new_node(NODE_STRING);
        node->string.index = add_string_literal(token.name);
        next_token();
        return node;
    }

    /*
     * An identifier is either:
     *   - a qualified name: `namespace.identifier`
     *   - a variable read: `x`
     *   - a function call: `name(...)` or `namespace.name(...)`
     * We only know which one after seeing the next token(s).
     */
    if (token.type == TOK_IDENT) {
        char first[MAX_NAME];
        int ident_line = token.line;
        strcpy(first, token.name);
        next_token();

        /* Qualified name: namespace.identifier or namespace.identifier(...) */
        if (token.type == TOK_DOT) {
            char second[MAX_NAME];
            next_token();
            if (token.type != TOK_IDENT) {
                error("expected identifier after '.' in qualified name");
            }
            strcpy(second, token.name);
            next_token();

            if (token.type == TOK_LPAREN) {
                /* namespace.name(arguments) */
                struct ASTNode *node;
                next_token();

                {
                    char qualified[MAX_NAME * 2];
                    size_t length;
                    node = new_node(NODE_CALL);
                    snprintf(qualified, sizeof(qualified),
                             "%s.%s", first, second);
                    length = strlen(qualified);
                    if (length >= sizeof(node->call.name)) {
                        error("qualified function name too long");
                    }
                    memcpy(node->call.name, qualified, length + 1);
                }

                if (token.type != TOK_RPAREN) {
                    if (node->call.argument_count >= node->call.argument_capacity) {
                        grow_call_arguments(node);
                    }
                    node->call.arguments[node->call.argument_count++] =
                        parse_expression();
                    while (token.type == TOK_COMMA) {
                        next_token();
                        if (node->call.argument_count >= node->call.argument_capacity) {
                            grow_call_arguments(node);
                        }
                        node->call.arguments[node->call.argument_count++] =
                            parse_expression();
                    }
                }

                expect(TOK_RPAREN);
                return node;
            }

            /* expr.field: struct field access */
            {
                struct ASTNode *node = new_node(NODE_STRUCT_ACCESS);
                /* Build a temporary identifier node for the object. */
                struct ASTNode *obj = new_node(NODE_IDENTIFIER);
                strcpy(obj->identifier.name, first);
                obj->line = node->line;
                node->struct_access.object = obj;
                strcpy(node->struct_access.field, second);
                /* Resolve the field offset now if the object is a known struct. */
                node->struct_access.field_index = -1;
                node->struct_access.field_offset = 0;
                return node;
            }
        }

        if (token.type == TOK_LPAREN) {
            struct ASTNode *node;
            next_token();

            node = new_node(NODE_CALL);
            strcpy(node->call.name, first);

            if (token.type != TOK_RPAREN) {
                if (node->call.argument_count >= node->call.argument_capacity) {
                    grow_call_arguments(node);
                }
                node->call.arguments[node->call.argument_count++] =
                    parse_expression();
                while (token.type == TOK_COMMA) {
                    next_token();
                    if (node->call.argument_count >= node->call.argument_capacity) {
                        grow_call_arguments(node);
                    }
                    node->call.arguments[node->call.argument_count++] =
                        parse_expression();
                }
            }

            expect(TOK_RPAREN);
            return node;
        }

        /* Subscript: name[index] */
        if (token.type == TOK_LBRACKET) {
            struct ASTNode *node = new_node(NODE_INDEX);
            struct ASTNode *base = new_node(NODE_IDENTIFIER);
            node->line = ident_line;
            strcpy(base->identifier.name, first);
            base->line = ident_line;
            node->index.base = base;
            next_token(); /* '[' */
            node->index.index = parse_expression();
            expect(TOK_RBRACKET);
            return node;
        }

        /* No '.', '(', or '[' followed the name, so this is a variable read. */
        {
            struct ASTNode *node = new_node(NODE_IDENTIFIER);
            node->line = ident_line;
            strcpy(node->identifier.name, first);
            return node;
        }
    }

    /* Parentheses just group a smaller expression. */
    if (token.type == TOK_LPAREN) {
        struct ASTNode *node;
        next_token();
        node = parse_expression();
        expect(TOK_RPAREN);
        return node;
    }

    error("unexpected '%s' in expression", token.name);
    return NULL;
}

/*
 * Unary minus is represented as "0 - value". A minus directly in front of a
 * floating-point literal is folded into the literal so that negative zero
 * keeps its sign and the exact bit pattern is emitted by the backends.
 */
struct ASTNode *parse_unary(void) {
    if (token.type == TOK_MINUS) {
        struct ASTNode *operand;
        struct ASTNode *node;

        next_token();
        operand = parse_unary();
        if (operand->type == NODE_FNUMBER) {
            operand->float_number.value = -operand->float_number.value;
            return operand;
        }

        node = new_node(NODE_BINARY);
        node->line = operand->line;
        node->binary.op = TOK_MINUS;
        node->binary.left = new_node(NODE_NUMBER);
        node->binary.left->number.value = 0;
        node->binary.right = operand;
        return node;
    }

    if (token.type == TOK_AMP) {
        struct ASTNode *node = new_node(NODE_ADDR);
        next_token();
        node->unary.operand = parse_unary();
        return node;
    }

    if (token.type == TOK_STAR) {
        struct ASTNode *node = new_node(NODE_DEREF);
        next_token();
        node->unary.operand = parse_unary();
        return node;
    }

    return parse_primary();
}

/* * and / bind more tightly than + and -. */
struct ASTNode *parse_multiplication(void) {
    struct ASTNode *left = parse_unary();

    while (token.type == TOK_STAR || token.type == TOK_SLASH) {
        struct ASTNode *node = new_node(NODE_BINARY);
        node->binary.op = token.type;
        next_token();
        node->binary.left = left;
        node->binary.right = parse_unary();
        left = node;
    }

    return left;
}

/* + and - bind less tightly than * and /. */
struct ASTNode *parse_addition(void) {
    struct ASTNode *left = parse_multiplication();

    while (token.type == TOK_PLUS || token.type == TOK_MINUS) {
        struct ASTNode *node = new_node(NODE_BINARY);
        node->binary.op = token.type;
        next_token();
        node->binary.left = left;
        node->binary.right = parse_multiplication();
        left = node;
    }

    return left;
}

/*
 * Comparisons have the lowest precedence in MiniC, so this is the top of
 * the expression parser.
 */
struct ASTNode *parse_expression(void) {
    struct ASTNode *left = parse_addition();

    while (token.type == TOK_LT || token.type == TOK_GT ||
           token.type == TOK_EQ || token.type == TOK_NEQ) {
        struct ASTNode *node = new_node(NODE_BINARY);
        node->binary.op = token.type;
        next_token();
        node->binary.left = left;
        node->binary.right = parse_addition();
        left = node;
    }

    return left;
}

static void *grow_to(void *ptr, int new_cap, size_t elem_size) {
    void *grown = realloc(ptr, (size_t)new_cap * elem_size);
    if (!grown) {
        error("out of memory");
    }
    return grown;
}

static void *grow_array(void *ptr, int *cap, size_t elem_size) {
    int new_cap = *cap * 2;
    void *grown = grow_to(ptr, new_cap, elem_size);
    *cap = new_cap;
    return grown;
}

static void grow_block_statements(struct ASTNode *block) {
    block->block.statements = (struct ASTNode **)grow_array(
        block->block.statements, &block->block.capacity, sizeof(struct ASTNode *));
}

static void grow_call_arguments(struct ASTNode *node) {
    node->call.arguments = (struct ASTNode **)grow_array(
        node->call.arguments, &node->call.argument_capacity, sizeof(struct ASTNode *));
}

/*
 * Parse statements until the matching '}'. The caller consumes the braces.
 */
struct ASTNode *parse_block(void) {
    struct ASTNode *block = new_node(NODE_BLOCK);

    while (token.type != TOK_RBRACE && token.type != TOK_EOF) {
        if (block->block.count >= block->block.capacity) {
            grow_block_statements(block);
        }
        block->block.statements[block->block.count++] = parse_statement();
    }

    return block;
}

static struct ASTNode *parse_braced_block(void) {
    struct ASTNode *block;
    expect(TOK_LBRACE);
    block = parse_block();
    expect(TOK_RBRACE);
    return block;
}

/*
 * Parse a statement body: either a brace-delimited block or a single
 * statement wrapped in a NODE_BLOCK. This lets `if (c) return x;`,
 * `while (c) x = x + 1;`, `for (...) return x;` etc. work without braces.
 */
static struct ASTNode *parse_statement_or_block(void) {
    if (token.type == TOK_LBRACE) {
        return parse_braced_block();
    }

    {
        struct ASTNode *block = new_node(NODE_BLOCK);
        block->block.statements[block->block.count++] = parse_statement();
        return block;
    }
}

/*
 * A statement is one complete action: return, if, while, for, a variable
 * declaration, an assignment, or an expression followed by a semicolon.
 */
struct ASTNode *parse_statement(void) {
    if (token.type == TOK_RETURN) {
        struct ASTNode *node;
        next_token();

        node = new_node(NODE_RETURN);
        node->return_statement.expression = parse_expression();
        expect(TOK_SEMI);
        return node;
    }

    if (token.type == TOK_IF) {
        struct ASTNode *node;
        next_token();

        node = new_node(NODE_IF);
        expect(TOK_LPAREN);
        node->if_statement.condition = parse_expression();
        expect(TOK_RPAREN);

        node->if_statement.then_body = parse_statement_or_block();

        node->if_statement.else_body = NULL;
        if (token.type == TOK_ELSE) {
            next_token();
            if (token.type == TOK_IF) {
                /* elif: else if (cond) { ... } chains as a nested if */
                node->if_statement.else_body = parse_statement();
            } else {
                node->if_statement.else_body = parse_statement_or_block();
            }
        }

        return node;
    }

    /*
     * --- while loop ---
     *
     * while (condition) { body }
     *
     * The condition is any expression (semantic type-checking is not
     * performed in this compiler). The body is a brace-delimited block.
     */
    if (token.type == TOK_WHILE) {
        struct ASTNode *node;
        next_token();

        node = new_node(NODE_WHILE);
        expect(TOK_LPAREN);
        node->while_statement.condition = parse_expression();
        expect(TOK_RPAREN);

        node->while_statement.body = parse_statement_or_block();

        return node;
    }

    /*
     * --- defer statement ---
     *
     * defer { ... }
     *
     * The body block runs when the enclosing scope exits.
     * Multiple defers run in LIFO order.
     */
    if (token.type == TOK_DEFER) {
        struct ASTNode *node;
        next_token();

        node = new_node(NODE_DEFER);
        expect(TOK_LBRACE);
        node->defer_statement.body = parse_block();
        expect(TOK_RBRACE);

        return node;
    }

    /*
     * --- for loop ---
     *
     * for ([type] name = init; condition; update) { body }
     *
     * The type is optional: `for (i = 0; ...)` defaults to i32, while
     * `for (i32 i = 0; ...)` uses the written type. The update is typically
     * an assignment such as `i = i + 1` and is followed by ')' rather than
     * ';', so it is parsed directly.
     */
    if (token.type == TOK_FOR) {
        struct ASTNode *node;
        struct ASTNode *initializer = NULL;
        next_token();

        node = new_node(NODE_FOR);
        expect(TOK_LPAREN);

        /* Initializer: declare the loop counter. */
        if (is_type_token(token.type)) {
            TypeSpec spec = parse_type_spec();
            if (spec.array_length > 0) {
                error("array declarations are not allowed in 'for' initializer");
            }
            if (token.type != TOK_IDENT) {
                error("expected a variable name after type");
            }
            {
                char name[MAX_NAME];
                strcpy(name, token.name);
                next_token();
                expect(TOK_ASSIGN);
                initializer = new_node(NODE_VAR_DECL);
                initializer->var_decl.type = spec.base;
                initializer->var_decl.pointer_depth = spec.pointer_depth;
                initializer->var_decl.is_heap = spec.is_heap;
                initializer->var_decl.is_nullable = spec.is_nullable;
                initializer->var_decl.struct_index = spec.struct_index;
                initializer->var_decl.enum_index = spec.enum_index;
                strcpy(initializer->var_decl.name, name);
                initializer->var_decl.initializer = parse_expression();
            }
        } else if (token.type == TOK_IDENT) {
            char name[MAX_NAME];
            strcpy(name, token.name);
            next_token();
            expect(TOK_ASSIGN);
            initializer = new_node(NODE_VAR_DECL);
            initializer->var_decl.type = TYPE_I32;
            strcpy(initializer->var_decl.name, name);
            initializer->var_decl.initializer = parse_expression();
        } else {
            error("expected a type or variable name in 'for' initializer");
        }

        node->for_statement.initializer = initializer;

        expect(TOK_SEMI);
        node->for_statement.condition = parse_expression();
        expect(TOK_SEMI);

        /* Update: typically an assignment such as `i = i + 1`. It is
         * followed by ')' rather than ';', so parse it directly. */
        {
            struct ASTNode *update = NULL;
            if (token.type == TOK_IDENT) {
                LexerState saved = save_lexer();
                char name[MAX_NAME];
                strcpy(name, token.name);
                next_token();
                if (token.type == TOK_ASSIGN || is_compound_assign_op(token.type)) {
                    DriftTokenType assign_op = token.type;
                    next_token();
                    update = new_node(NODE_ASSIGN);
                    update->assign.op = assign_op;
                    strcpy(update->assign.name, name);
                    update->assign.has_field = 0;
                    update->assign.field[0] = '\0';
                    update->assign.expression = parse_expression();
                } else {
                    restore_lexer(saved);
                }
            }
            if (!update) {
                struct ASTNode *expression = parse_expression();
                update = new_node(NODE_EXPRESSION_STATEMENT);
                update->expression_statement.expression = expression;
            }
            node->for_statement.update = update;
        }

        expect(TOK_RPAREN);

        node->for_statement.body = parse_statement_or_block();

        return node;
    }

    if (token.type == TOK_BREAK) {
        next_token();
        expect(TOK_SEMI);
        return new_node(NODE_BREAK);
    }

    if (token.type == TOK_CONTINUE) {
        next_token();
        expect(TOK_SEMI);
        return new_node(NODE_CONTINUE);
    }

    int is_const = 0;
    if (token.type == TOK_CONST) {
        is_const = 1;
        next_token();
    }

    /* struct Name var; */
    if (token.type == TOK_STRUCT) {
        next_token();
        if (token.type != TOK_IDENT) {
            error("expected struct name after 'struct'");
        }
        char struct_name[MAX_NAME];
        strcpy(struct_name, token.name);
        next_token();
        int si = find_struct_def(struct_name);
        if (si < 0) {
            error("undefined struct '%s'", struct_name);
        }
        if (token.type != TOK_IDENT) {
            error("expected variable name after struct type");
        }
        struct ASTNode *node = new_node(NODE_VAR_DECL);
        node->var_decl.type = TYPE_STRUCT;
        node->var_decl.pointer_depth = 0;
        node->var_decl.is_heap = 0;
        node->var_decl.is_const = is_const;
        node->var_decl.struct_index = si;
        strcpy(node->var_decl.name, token.name);
        node->var_decl.initializer = NULL;
        next_token();
        expect(TOK_SEMI);
        return node;
    }

    if (is_type_token(token.type)) {
        struct ASTNode *node;
        TypeSpec spec = parse_type_spec();
        int decl_line = current_line;

        node = new_node(NODE_VAR_DECL);
        node->line = decl_line;
        node->var_decl.type = spec.base;
        node->var_decl.pointer_depth = spec.pointer_depth;
        node->var_decl.is_heap = spec.is_heap;
        node->var_decl.is_nullable = spec.is_nullable;
        node->var_decl.is_const = is_const;
        node->var_decl.struct_index = spec.struct_index;
        node->var_decl.enum_index = spec.enum_index;
        node->var_decl.array_length = spec.array_length;
        if (token.type != TOK_IDENT) {
            error("expected a variable name after '%s'", type_name(spec.base));
        }
        strcpy(node->var_decl.name, token.name);
        next_token();

        /* Also accept the post-identifier array suffix: i32 a[3]; */
        if (token.type == TOK_LBRACKET) {
            if (spec.array_length > 0) {
                error("multi-dimensional arrays are not supported");
            }
            spec.array_length = parse_array_suffix();
            if (spec.is_heap) {
                error("heap arrays are not supported");
            }
            node->var_decl.array_length = spec.array_length;
        }

        node->var_decl.initializer = NULL;
        if (token.type == TOK_ASSIGN) {
            next_token();
            if (spec.array_length > 0) {
                if (token.type != TOK_LBRACE) {
                    error_at(decl_line,
                             "array '%s' requires an initializer list",
                             node->var_decl.name);
                }
                node->var_decl.initializer =
                    parse_array_initializer(spec.array_length, decl_line);
            }
            else {
                node->var_decl.initializer = parse_expression();
            }
        }

        if (spec.array_length > 0) {
            long long bytes = (long long)spec.array_length *
                type_element_size(spec.base, spec.pointer_depth,
                                  spec.struct_index);
            if (bytes > MAX_ARRAY_BYTES) {
                error_at(decl_line, "array '%s' exceeds maximum size of %d bytes",
                         node->var_decl.name, MAX_ARRAY_BYTES);
            }
        }

        expect(TOK_SEMI);
        return node;
    }

    if (is_const) {
        error("expected a type after 'const', found '%s'", token.name);
    }

    /* Dereference assignment: *ptr = expr; */
    if (token.type == TOK_STAR) {
        LexerState saved = save_lexer();
        struct ASTNode *target = NULL;
        /* Try to parse a dereference target */
        if (token.type == TOK_STAR) {
            next_token();
            target = parse_unary();
            /* We parsed *target as unary; target is the operand. */
        }
        if (target && token.type == TOK_ASSIGN) {
            struct ASTNode *node = new_node(NODE_DEREF_ASSIGN);
            node->deref_assign.target = target;
            next_token();
            node->deref_assign.expression = parse_expression();
            expect(TOK_SEMI);
            return node;
        }
        restore_lexer(saved);
    }

    /*
     * A statement that starts with an identifier is either an assignment
     * or an expression statement. Peek one token ahead to tell them apart.
     */
    if (token.type == TOK_IDENT) {
        LexerState saved = save_lexer();
        char name[MAX_NAME];
        int stmt_line = token.line;

        strcpy(name, token.name);
        next_token();

        /* Array element assignment: name[index] op= expr; */
        if (token.type == TOK_LBRACKET) {
            struct ASTNode *node = parse_index_assignment_tail(name, stmt_line);
            expect(TOK_SEMI);
            return node;
        }

        if (token.type == TOK_ASSIGN || is_compound_assign_op(token.type)) {
            DriftTokenType assign_op = token.type;
            struct ASTNode *node;
            next_token();

            node = new_node(NODE_ASSIGN);
            node->assign.op = assign_op;
            strcpy(node->assign.name, name);
            node->assign.has_field = 0;
            node->assign.field[0] = '\0';
            node->assign.expression = parse_expression();
            expect(TOK_SEMI);
            return node;
        }

        /* Struct field assignment: identifier.field = expr (or +=, -=, etc.) */
        if (token.type == TOK_DOT) {
            char field[MAX_NAME];
            next_token();
            if (token.type == TOK_IDENT) {
                strcpy(field, token.name);
                next_token();
                if (token.type == TOK_ASSIGN || is_compound_assign_op(token.type)) {
                    DriftTokenType assign_op = token.type;
                    struct ASTNode *node;
                    next_token();

                    node = new_node(NODE_ASSIGN);
                    node->assign.op = assign_op;
                    strcpy(node->assign.name, name);
                    strcpy(node->assign.field, field);
                    node->assign.has_field = 1;
                    node->assign.expression = parse_expression();
                    expect(TOK_SEMI);
                    return node;
                }
            }
        }

        restore_lexer(saved);
    }

    {
        struct ASTNode *node = new_node(NODE_EXPRESSION_STATEMENT);
        node->expression_statement.expression = parse_expression();
        expect(TOK_SEMI);
        return node;
    }
}

/*
 * Parse an import statement:
 *
 *     import("module1", "module2");
 *     import("std.maths");
 *
 * Module names are string literals. Multiple modules may be imported
 * in a single statement, separated by commas.
 */
struct ASTNode *parse_import_statement(void) {
    struct ASTNode *node = new_node(NODE_IMPORT);
    int line = node->line;

    /* Consume the 'import' keyword. */
    expect(TOK_IMPORT);

    /* Expect '(' */
    if (token.type != TOK_LPAREN) {
        error_at(line, "expected '(' after 'import' keyword");
    }
    next_token();

    /* Parse comma-separated module name strings. */
    if (token.type == TOK_RPAREN) {
        error_at(line, "expected at least one module name in import");
    }

    while (token.type != TOK_RPAREN) {
        if (node->import_statement.count >= MAX_IMPORTS) {
            error_at(line, "too many modules in import statement");
        }

        if (token.type != TOK_STRING) {
            error_at(line,
                     "expected a string literal for module name, "
                     "found '%s'",
                     token_type_name(token.type));
        }

        strcpy(node->import_statement.names[
                   node->import_statement.count],
               token.name);
        node->import_statement.count++;
        next_token();

        if (token.type == TOK_COMMA) {
            next_token();
            if (token.type == TOK_RPAREN) {
                error_at(line, "expected module name after ','");
            }
        } else if (token.type != TOK_RPAREN) {
            error_at(line, "expected ',' or ')' after module name");
        }
    }

    next_token(); /* consume ')' */

    /* Expect semicolon terminator. */
    if (token.type != TOK_SEMI) {
        error_at(line, "expected ';' after import statement");
    }
    next_token();

    return node;
}

/*
 * Functions look like:
 *
 *     i32 name(i32 parameter, f64 another) { ... }
 *     void name(i32 parameter) { ... }
 *
 * A declaration terminated by ';' instead of a body is a prototype. Imported
 * modules export their interface through prototypes, which may be qualified:
 *
 *     void io.println(str text);
 *
 * The return type and every parameter type are required.
 */
static void grow_parameters(struct ASTNode *node) {
    int new_cap = node->function.parameter_capacity * 2;
    node->function.parameters = (char **)grow_to(node->function.parameters, new_cap, sizeof(char *));
    node->function.parameter_types = (Type *)grow_to(node->function.parameter_types, new_cap, sizeof(Type));
    node->function.parameter_pointer_depths = (int *)grow_to(node->function.parameter_pointer_depths, new_cap, sizeof(int));
    node->function.parameter_is_heap = (int *)grow_to(node->function.parameter_is_heap, new_cap, sizeof(int));
    node->function.parameter_is_nullable = (int *)grow_to(node->function.parameter_is_nullable, new_cap, sizeof(int));
    node->function.parameter_capacity = new_cap;
}

struct ASTNode *parse_function(void) {
    struct ASTNode *node;
    TypeSpec ret;
    char name[MAX_NAME];
    int qualified = 0;

    node = new_node(NODE_FUNCTION);
    if (token.type == TOK_VOID) {
        /* void is only valid as a function return type. */
        next_token();
        node->function.return_type = TYPE_VOID;
        node->function.return_pointer_depth = 0;
        node->function.return_is_heap = 0;
    } else {
        ret = parse_type_spec();
        if (ret.array_length > 0) {
            error("array types are not supported as function return types");
        }
        node->function.return_type = ret.base;
        node->function.return_pointer_depth = ret.pointer_depth;
        node->function.return_is_heap = ret.is_heap;
        node->function.return_is_nullable = ret.is_nullable;
    }
    if (token.type != TOK_IDENT) {
        error("expected a function name");
    }
    snprintf(name, sizeof(name), "%s", token.name);
    next_token();

    /* Qualified names are allowed for imported function prototypes only. */
    if (token.type == TOK_DOT) {
        char second[MAX_NAME];
        char full_name[MAX_NAME * 2];
        next_token();
        if (token.type != TOK_IDENT) {
            error("expected identifier after '.' in function name");
        }
        snprintf(second, sizeof(second), "%s", token.name);
        next_token();
        snprintf(full_name, sizeof(full_name), "%s.%s", name, second);
        if (strlen(full_name) >= sizeof(node->function.name)) {
            error("qualified function name too long");
        }
        strcpy(name, full_name);
        qualified = 1;
    }
    strcpy(node->function.name, name);

    expect(TOK_LPAREN);
    node->function.parameter_count = 0;

    if (token.type != TOK_RPAREN) {
        for (;;) {
            TypeSpec pspec;
            if (token.type == TOK_VOID) {
                error("parameter cannot have type 'void'");
            }
            if (node->function.parameter_count >= node->function.parameter_capacity) {
                grow_parameters(node);
            }
            pspec = parse_type_spec();
            if (pspec.array_length > 0) {
                error("array types are not supported as function parameters");
            }
            node->function.parameter_types[node->function.parameter_count] = pspec.base;
            node->function.parameter_pointer_depths[node->function.parameter_count] = pspec.pointer_depth;
            node->function.parameter_is_heap[node->function.parameter_count] = pspec.is_heap;
            node->function.parameter_is_nullable[node->function.parameter_count] = pspec.is_nullable;
            if (token.type != TOK_IDENT) {
                error("expected a parameter name");
            }
            {
                size_t namelen = strlen(token.name) + 1;
                char *pname = (char *)malloc(namelen);
                if (!pname) {
                    error("out of memory");
                }
                memcpy(pname, token.name, namelen);
                node->function.parameters[node->function.parameter_count] = pname;
            }
            node->function.parameter_count++;
            next_token();

            if (token.type != TOK_COMMA) {
                break;
            }
            next_token();
        }
    }

    expect(TOK_RPAREN);

    /* Prototype: no body. Used by imported module interface files. */
    if (token.type == TOK_SEMI) {
        next_token();
        node->function.body = NULL;
        return node;
    }
    if (qualified) {
        error("qualified function definitions are not supported");
    }
    node->function.body = parse_braced_block();
    return node;
}

/*
 * Parse a struct declaration:
 *
 *     struct Name {
 *         type field;
 *         type field;
 *     };
 *
 * Fields must be scalar types (no nesting, no arrays). Each field gets a
 * sequential offset; the struct is laid out contiguously with no padding
 * beyond field alignment (i8/i16/char = 1/2 bytes, i32/ui32/f32 = 4 bytes,
 * f64/str = 8 bytes).
 */
struct ASTNode *parse_struct_decl(void) {
    struct ASTNode *node;
    int struct_index;
    int i;

    /* Consume 'struct' keyword. */
    next_token();

    if (token.type != TOK_IDENT) {
        error("expected struct name after 'struct'");
    }
    {
        char name[MAX_NAME];
        strcpy(name, token.name);
        next_token();

        /* Register the struct definition. Error on redefinition. */
        if (find_struct_def(name) >= 0) {
            error("redefinition of struct '%s'", name);
        }
        struct_index = add_struct_def(name);

        expect(TOK_LBRACE);

        node = new_node(NODE_STRUCT_DECL);
        strcpy(node->struct_decl.name, name);
        node->struct_decl.field_count = 0;
        node->struct_decl.total_size = 0;

        while (token.type != TOK_RBRACE && token.type != TOK_EOF) {
            TypeSpec fspec;
            StructField *field;

            if (node->struct_decl.field_count >= MAX_STRUCT_FIELDS) {
                error("too many fields in struct '%s'", name);
            }

            fspec = parse_type_spec();
            if (fspec.array_length > 0) {
                error("array fields are not supported in structs");
            }
            if (token.type != TOK_IDENT) {
                error("expected field name after type in struct '%s'", name);
            }
            strcpy(node->struct_decl.fields[node->struct_decl.field_count].name,
                   token.name);
            next_token();
            expect(TOK_SEMI);

            field = &node->struct_decl.fields[node->struct_decl.field_count];
            field->type = fspec.base;
            field->pointer_depth = fspec.pointer_depth;
            field->is_heap = fspec.is_heap;
            field->is_nullable = fspec.is_nullable;

            /* Field size: pointers are 8 bytes; otherwise type_size. */
            if (field->pointer_depth > 0) {
                field->size = 8;
            } else {
                field->size = type_size(field->type);
                if (field->size == 0 && field->type == TYPE_STRUCT) {
                    error("nested structs are not supported");
                }
            }

            /* Align offset to field size. */
            node->struct_decl.total_size =
                (node->struct_decl.total_size + field->size - 1) & ~(field->size - 1);
            field->offset = node->struct_decl.total_size;
            node->struct_decl.total_size += field->size;

            node->struct_decl.field_count++;
        }

        expect(TOK_RBRACE);
        expect(TOK_SEMI);

        node->struct_decl.total_size = node->struct_decl.total_size;

        /* Register in the global struct definition table. */
        {
            StructDef *def = &struct_defs[struct_index];
            strcpy(def->name, name);
            def->field_count = node->struct_decl.field_count;
            def->total_size = node->struct_decl.total_size;
            for (i = 0; i < node->struct_decl.field_count; i++) {
                def->fields[i] = node->struct_decl.fields[i];
            }
        }
    }

    return node;
}

/*
 * Evaluate an integer constant expression used as an enumerator value.
 * C-style enum values may be negative, reference earlier enumerators, and
 * use the integer arithmetic operators.
 */
static int eval_enum_const_expr(struct ASTNode *node) {
    int left;
    int right;

    if (!node) {
        error("expected an integer constant expression in enum");
    }
    switch (node->type) {
    case NODE_NUMBER:
        return node->number.value;
    case NODE_IDENTIFIER: {
        int value;
        if (find_enum_constant(node->identifier.name, &value)) {
            return value;
        }
        error_at(node->line, "undefined enumerator '%s' in enum constant expression",
                 node->identifier.name);
        return 0;
    }
    case NODE_BINARY:
        left = eval_enum_const_expr(node->binary.left);
        right = eval_enum_const_expr(node->binary.right);
        switch (node->binary.op) {
        case TOK_PLUS:  return left + right;
        case TOK_MINUS: return left - right;
        case TOK_STAR:  return left * right;
        case TOK_SLASH:
            if (right == 0) {
                error_at(node->line, "division by zero in enum constant expression");
            }
            return left / right;
        default:
            error_at(node->line, "invalid operator in enum constant expression");
            return 0;
        }
    default:
        error_at(node->line, "expected an integer constant expression in enum");
        return 0;
    }
}

/*
 * Parse a C-style enum declaration:
 *
 *     enum Name {
 *         A,
 *         B = 10,
 *         C,
 *     };
 *
 * Enumerators start at 0 and increment by 1 unless given an explicit integer
 * constant value. They are registered as file-scope integer constants, so they
 * can be used anywhere an integer expression is expected.
 */
struct ASTNode *parse_enum_decl(void) {
    struct ASTNode *node;
    char name[MAX_NAME];
    int enum_index;
    int next_value = 0;

    expect(TOK_ENUM);
    if (token.type != TOK_IDENT) {
        error("expected enum name after 'enum'");
    }
    strcpy(name, token.name);
    next_token();

    enum_index = add_enum_def(name);
    node = new_node(NODE_ENUM_DECL);
    strcpy(node->enum_decl.name, name);
    node->enum_decl.enum_index = enum_index;

    expect(TOK_LBRACE);

    while (token.type != TOK_RBRACE && token.type != TOK_EOF) {
        char enumerator[MAX_NAME];
        if (token.type != TOK_IDENT) {
            error("expected enumerator name in enum '%s'", name);
        }
        strcpy(enumerator, token.name);
        next_token();

        if (token.type == TOK_ASSIGN) {
            next_token();
            next_value = eval_enum_const_expr(parse_expression());
        }

        add_enum_constant(enumerator, next_value, enum_index);
        next_value++;

        if (token.type == TOK_COMMA) {
            next_token();
        } else {
            break;
        }
    }

    expect(TOK_RBRACE);
    expect(TOK_SEMI);
    return node;
}

/*
 * A Drift file is a list of import statements and function declarations.
 * Import statements may appear anywhere at the top level.
 */
static void grow_program_functions(struct ASTNode *program) {
    program->program.functions = (struct ASTNode **)grow_array(
        program->program.functions, &program->program.function_capacity,
        sizeof(struct ASTNode *));
}

static void grow_program_imports(struct ASTNode *program) {
    program->program.imports = (struct ASTNode **)grow_array(
        program->program.imports, &program->program.import_capacity,
        sizeof(struct ASTNode *));
}

struct ASTNode *parse_program(void) {
    struct ASTNode *program = new_node(NODE_PROGRAM);
    program->program.function_count = 0;
    program->program.import_count = 0;

    while (token.type != TOK_EOF) {
        if (token.type == TOK_IMPORT) {
            if (program->program.import_count >= program->program.import_capacity) {
                grow_program_imports(program);
            }
            program->program.imports[program->program.import_count++] =
                parse_import_statement();
        } else if (token.type == TOK_STRUCT) {
            if (program->program.function_count >= program->program.function_capacity) {
                grow_program_functions(program);
            }
            program->program.functions[program->program.function_count++] =
                parse_struct_decl();
        } else if (token.type == TOK_ENUM) {
            /* `enum Tag { ... };` declares an enum, while `enum Tag name(...)`
             * (or `enum Tag* name(...)`) is a function returning that enum.
             * Look past the tag to tell them apart and report a clear error
             * for a malformed enum declaration. */
            LexerState saved = save_lexer();
            int enum_line = token.line;
            char enum_tag[MAX_NAME];
            int is_enum_decl = 0;
            next_token(); /* 'enum' */
            if (token.type != TOK_IDENT) {
                error_at(enum_line, "expected enum name after 'enum'");
            }
            strcpy(enum_tag, token.name);
            next_token(); /* tag */
            if (token.type == TOK_LBRACE) {
                is_enum_decl = 1;
            } else if (token.type == TOK_STAR || token.type == TOK_BANG) {
                is_enum_decl = 0; /* pointer/heap return type */
            } else if (token.type == TOK_IDENT) {
                next_token(); /* function name */
                if (token.type != TOK_LPAREN) {
                    error_at(enum_line, "expected '{' after enum name '%s'",
                             enum_tag);
                }
            } else {
                error_at(enum_line, "expected '{' after enum name '%s'",
                         enum_tag);
            }
            restore_lexer(saved);

            if (program->program.function_count >= program->program.function_capacity) {
                grow_program_functions(program);
            }
            program->program.functions[program->program.function_count++] =
                is_enum_decl ? parse_enum_decl() : parse_function();
        } else {
            if (program->program.function_count >= program->program.function_capacity) {
                grow_program_functions(program);
            }
            program->program.functions[program->program.function_count++] =
                parse_function();
        }
    }

    return program;
}
