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

/* ================================================================
 * ERRORS AND MEMORY (definitions)
 * ================================================================ */

/*
 * Report a fatal error at a specific source line. Used by later phases
 * (code generation) where the current lexer line no longer matches the node
 * being processed, and by the parser when a token carries its own line.
 */
void error_at(int line, const char *format, ...) {
    va_list arguments;
    if (source_path) {
        fprintf(stderr, "%s:%d: error: ", source_path, line);
    } else {
        fprintf(stderr, "drift:%d: error: ", line);
    }
    va_start(arguments, format);
    vfprintf(stderr, format, arguments);
    va_end(arguments);
    fprintf(stderr, "\n");
    if (fatal_cleanup) {
        fatal_cleanup();
    }
    exit(1);
}

/*
 * Report a fatal error at the current line and exit.
 */
void error(const char *format, ...) {
    va_list arguments;
    if (source_path) {
        fprintf(stderr, "%s:%d: error: ", source_path, current_line);
    } else {
        fprintf(stderr, "drift:%d: error: ", current_line);
    }
    va_start(arguments, format);
    vfprintf(stderr, format, arguments);
    va_end(arguments);
    fprintf(stderr, "\n");
    if (fatal_cleanup) {
        fatal_cleanup();
    }
    exit(1);
}

/*
 * Allocate zeroed memory, exiting on failure.
 */
void *allocate(size_t size) {
    void *memory = calloc(1, size);
    if (!memory) {
        fprintf(stderr, "minicc: out of memory\n");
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

int add_float_literal(double value, int is_f32) {
    int i;

    for (i = 0; i < float_literal_count; i++) {
        /* Compare the bit pattern so +0.0 and -0.0 stay distinct. */
        if (float_literals[i].is_f32 == is_f32 &&
            memcmp(&float_literals[i].value, &value, sizeof(value)) == 0) {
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
           type == TOK_CHAR || type == TOK_BOOL || type == TOK_STR;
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

TypeSpec parse_type_spec(void) {
    TypeSpec spec;
    spec.base = TYPE_I32;
    spec.pointer_depth = 0;
    spec.is_heap = 0;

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
        next_token();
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
        node->function.parameter_count = 0;
        node->function.parameter_capacity = INITIAL_PARAMETER_CAPACITY;
        node->function.return_pointer_depth = 0;
        node->function.return_is_heap = 0;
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

        /* No '.' or '(' followed the name, so this is a variable read. */
        {
            struct ASTNode *node = new_node(NODE_IDENTIFIER);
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

/*
 * Parse statements until the matching '}'. The caller has already consumed
 * the opening '{' and will consume the closing '}'.
 */
static void grow_block_statements(struct ASTNode *block) {
    int new_cap = block->block.capacity * 2;
    struct ASTNode **grown = (struct ASTNode **)realloc(
        block->block.statements,
        (size_t)new_cap * sizeof(struct ASTNode *));
    if (!grown) {
        error("out of memory");
    }
    block->block.statements = grown;
    block->block.capacity = new_cap;
}

static void grow_call_arguments(struct ASTNode *node) {
    int new_cap = node->call.argument_capacity * 2;
    struct ASTNode **grown = (struct ASTNode **)realloc(
        node->call.arguments,
        (size_t)new_cap * sizeof(struct ASTNode *));
    if (!grown) {
        error("out of memory");
    }
    node->call.arguments = grown;
    node->call.argument_capacity = new_cap;
}

struct ASTNode *parse_block(void) {
    struct ASTNode *block = new_node(NODE_BLOCK);
    block->block.count = 0;

    while (token.type != TOK_RBRACE && token.type != TOK_EOF) {
        if (block->block.count >= block->block.capacity) {
            grow_block_statements(block);
        }
        block->block.statements[block->block.count++] = parse_statement();
    }

    return block;
}

/*
 * Parse a statement body: either a brace-delimited block or a single
 * statement wrapped in a NODE_BLOCK. This lets `if (c) return x;`,
 * `while (c) x = x + 1;`, `for (...) return x;` etc. work without braces.
 * The caller is responsible for consuming the closing brace when a block
 * is used; the single-statement path consumes its own semicolon via
 * parse_statement().
 */
static struct ASTNode *parse_statement_or_block(void) {
    struct ASTNode *block;

    if (token.type == TOK_LBRACE) {
        expect(TOK_LBRACE);
        block = parse_block();
        expect(TOK_RBRACE);
        return block;
    }

    block = new_node(NODE_BLOCK);
    block->block.statements = (struct ASTNode **)allocate(
        INITIAL_STATEMENT_CAPACITY * sizeof(struct ASTNode *));
    block->block.count = 1;
    block->block.capacity = INITIAL_STATEMENT_CAPACITY;
    block->block.statements[0] = parse_statement();
    return block;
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

    if (token.type == TOK_I8 || token.type == TOK_I16 || token.type == TOK_I32 ||
        token.type == TOK_UI8 || token.type == TOK_UI16 || token.type == TOK_UI32 ||
        token.type == TOK_I64 || token.type == TOK_CHAR || token.type == TOK_F32 ||
        token.type == TOK_F64 || token.type == TOK_BOOL || token.type == TOK_STR) {
        struct ASTNode *node;
        TypeSpec spec = parse_type_spec();

        node = new_node(NODE_VAR_DECL);
        node->var_decl.type = spec.base;
        node->var_decl.pointer_depth = spec.pointer_depth;
        node->var_decl.is_heap = spec.is_heap;
        node->var_decl.is_const = is_const;
        node->var_decl.struct_index = spec.struct_index;
        if (token.type != TOK_IDENT) {
            error("expected a variable name after '%s'", type_name(spec.base));
        }
        strcpy(node->var_decl.name, token.name);
        next_token();

        node->var_decl.initializer = NULL;
        if (token.type == TOK_ASSIGN) {
            next_token();
            node->var_decl.initializer = parse_expression();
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

        strcpy(name, token.name);
        next_token();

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
    char **grown_names = (char **)realloc(
        node->function.parameters,
        (size_t)new_cap * sizeof(char *));
    Type *grown_types = (Type *)realloc(
        node->function.parameter_types,
        (size_t)new_cap * sizeof(Type));
    int *grown_depths = (int *)realloc(
        node->function.parameter_pointer_depths,
        (size_t)new_cap * sizeof(int));
    int *grown_heap = (int *)realloc(
        node->function.parameter_is_heap,
        (size_t)new_cap * sizeof(int));
    if (!grown_names || !grown_types || !grown_depths || !grown_heap) {
        error("out of memory");
    }
    node->function.parameters = grown_names;
    node->function.parameter_types = grown_types;
    node->function.parameter_pointer_depths = grown_depths;
    node->function.parameter_is_heap = grown_heap;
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
        node->function.return_type = ret.base;
        node->function.return_pointer_depth = ret.pointer_depth;
        node->function.return_is_heap = ret.is_heap;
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
            node->function.parameter_types[node->function.parameter_count] = pspec.base;
            node->function.parameter_pointer_depths[node->function.parameter_count] = pspec.pointer_depth;
            node->function.parameter_is_heap[node->function.parameter_count] = pspec.is_heap;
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
    expect(TOK_LBRACE);
    node->function.body = parse_block();
    expect(TOK_RBRACE);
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
 * A Drift file is a list of import statements and function declarations.
 * Import statements may appear anywhere at the top level.
 */
static void grow_program_functions(struct ASTNode *program) {
    int new_cap = program->program.function_capacity * 2;
    struct ASTNode **grown = (struct ASTNode **)realloc(
        program->program.functions,
        (size_t)new_cap * sizeof(struct ASTNode *));
    if (!grown) {
        error("out of memory");
    }
    program->program.functions = grown;
    program->program.function_capacity = new_cap;
}

static void grow_program_imports(struct ASTNode *program) {
    int new_cap = program->program.import_capacity * 2;
    struct ASTNode **grown = (struct ASTNode **)realloc(
        program->program.imports,
        (size_t)new_cap * sizeof(struct ASTNode *));
    if (!grown) {
        error("out of memory");
    }
    program->program.imports = grown;
    program->program.import_capacity = new_cap;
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
