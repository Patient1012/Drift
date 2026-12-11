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
 * TYPES
 * ================================================================ */

int is_float_type(Type type) {
    return type == TYPE_F32 || type == TYPE_F64;
}

int type_size(Type type) {
    return type == TYPE_F64 ? 8 : 4;
}

const char *type_name(Type type) {
    switch (type) {
    case TYPE_I8:   return "i8";
    case TYPE_I32:  return "i32";
    case TYPE_I16:  return "i16";
    case TYPE_CHAR: return "char";
    case TYPE_BOOL: return "bool";
    case TYPE_F32:  return "f32";
    case TYPE_F64:  return "f64";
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
           type == TOK_I64 || type == TOK_F32 || type == TOK_F64 ||
           type == TOK_CHAR || type == TOK_BOOL || type == TOK_STR;
}

/*
 * Read a type keyword and advance past it. Only the types implemented by
 * both backends are accepted; the others are reported as future work.
 */
Type parse_type(void) {
    Type type = TYPE_I32;

    switch (token.type) {
    case TOK_I8:   type = TYPE_I8; break;
    case TOK_I32:  type = TYPE_I32; break;
    case TOK_I16:  type = TYPE_I16; break;
    case TOK_CHAR: type = TYPE_CHAR; break;
    case TOK_BOOL: type = TYPE_BOOL; break;
    case TOK_F32:  type = TYPE_F32; break;
    case TOK_F64:  type = TYPE_F64; break;
    case TOK_I64:
    case TOK_STR:
        error("type '%s' is not supported yet", token.name);
        break;
    default:
        error("expected a type but found '%s'", token.name);
        break;
    }

    next_token();
    return type;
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
    return node;
}

/* ================================================================
 * PARSER
 *
 * Forward declarations for mutually recursive functions.
 * ================================================================ */

struct ASTNode *parse_expression(void);
struct ASTNode *parse_statement(void);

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

    /*
     * An identifier is either a variable read (`x`) or a function call
     * (`name(...)`). We only know which one after seeing the next token.
     */
    if (token.type == TOK_IDENT) {
        char name[MAX_NAME];
        strcpy(name, token.name);
        next_token();

        if (token.type == TOK_LPAREN) {
            struct ASTNode *node;
            next_token();

            node = new_node(NODE_CALL);
            strcpy(node->call.name, name);
            node->call.arguments = allocate(
                MAX_ARGUMENTS * sizeof(struct ASTNode *));
            node->call.argument_count = 0;

            /* Parse comma-separated arguments until the closing ')'. */
            if (token.type != TOK_RPAREN) {
                node->call.arguments[node->call.argument_count++] =
                    parse_expression();

                while (token.type == TOK_COMMA) {
                    next_token();
                    if (node->call.argument_count >= MAX_ARGUMENTS) {
                        error("too many arguments");
                    }
                    node->call.arguments[node->call.argument_count++] =
                        parse_expression();
                }
            }

            expect(TOK_RPAREN);
            return node;
        }

        /* No '(' followed the name, so this is a variable read. */
        {
            struct ASTNode *node = new_node(NODE_IDENTIFIER);
            strcpy(node->identifier.name, name);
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
        operand = parse_primary();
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
struct ASTNode *parse_block(void) {
    struct ASTNode *block = new_node(NODE_BLOCK);
    block->block.statements = allocate(
        MAX_STATEMENTS * sizeof(struct ASTNode *));
    block->block.count = 0;

    while (token.type != TOK_RBRACE && token.type != TOK_EOF) {
        if (block->block.count >= MAX_STATEMENTS) {
            error("too many statements in block");
        }
        block->block.statements[block->block.count++] = parse_statement();
    }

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

        expect(TOK_LBRACE);
        node->if_statement.then_body = parse_block();
        expect(TOK_RBRACE);

        node->if_statement.else_body = NULL;
        if (token.type == TOK_ELSE) {
            next_token();
            expect(TOK_LBRACE);
            node->if_statement.else_body = parse_block();
            expect(TOK_RBRACE);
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

        expect(TOK_LBRACE);
        node->while_statement.body = parse_block();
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
            Type type = parse_type();
            if (token.type != TOK_IDENT) {
                error("expected a variable name after type");
            }
            {
                char name[MAX_NAME];
                strcpy(name, token.name);
                next_token();
                expect(TOK_ASSIGN);
                initializer = new_node(NODE_VAR_DECL);
                initializer->var_decl.type = type;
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
                if (token.type == TOK_ASSIGN) {
                    next_token();
                    update = new_node(NODE_ASSIGN);
                    strcpy(update->assign.name, name);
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

        expect(TOK_LBRACE);
        node->for_statement.body = parse_block();
        expect(TOK_RBRACE);

        return node;
    }

    if (token.type == TOK_I8 || token.type == TOK_I16 || token.type == TOK_I32 ||
        token.type == TOK_I64 || token.type == TOK_CHAR || token.type == TOK_F32 ||
        token.type == TOK_F64 || token.type == TOK_BOOL) {
        struct ASTNode *node;
        Type type = parse_type();

        node = new_node(NODE_VAR_DECL);
        node->var_decl.type = type;
        if (token.type != TOK_IDENT) {
            error("expected a variable name after '%s'", type_name(type));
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

    /*
     * A statement that starts with an identifier is either an assignment
     * or an expression statement. Peek one token ahead to tell them apart.
     */
    if (token.type == TOK_IDENT) {
        LexerState saved = save_lexer();
        char name[MAX_NAME];

        strcpy(name, token.name);
        next_token();

        if (token.type == TOK_ASSIGN) {
            struct ASTNode *node;
            next_token();

            node = new_node(NODE_ASSIGN);
            strcpy(node->assign.name, name);
            node->assign.expression = parse_expression();
            expect(TOK_SEMI);
            return node;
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
 * Functions always look like:
 *
 *     i32 name(i32 parameter, f64 another) { ... }
 *
 * The return type and every parameter type are required.
 */
struct ASTNode *parse_function(void) {
    struct ASTNode *node;

    node = new_node(NODE_FUNCTION);
    node->function.return_type = parse_type();
    if (token.type != TOK_IDENT) {
        error("expected a function name");
    }
    strcpy(node->function.name, token.name);
    next_token();

    expect(TOK_LPAREN);
    node->function.parameter_count = 0;

    if (token.type != TOK_RPAREN) {
        if (node->function.parameter_count >= MAX_PARAMETERS) {
            error("too many parameters");
        }
        node->function.parameter_types[node->function.parameter_count] =
            parse_type();
        if (token.type != TOK_IDENT) {
            error("expected a parameter name");
        }
        strcpy(node->function.parameters[node->function.parameter_count],
               token.name);
        node->function.parameter_count++;
        next_token();

        while (token.type == TOK_COMMA) {
            next_token();
            if (node->function.parameter_count >= MAX_PARAMETERS) {
                error("too many parameters");
            }
            node->function.parameter_types[node->function.parameter_count] =
                parse_type();
            if (token.type != TOK_IDENT) {
                error("expected a parameter name");
            }
            strcpy(
                node->function.parameters[node->function.parameter_count],
                token.name);
            node->function.parameter_count++;
            next_token();
        }
    }

    expect(TOK_RPAREN);
    expect(TOK_LBRACE);
    node->function.body = parse_block();
    expect(TOK_RBRACE);
    return node;
}

/*
 * A Drift file is just a list of functions until end of file.
 */
struct ASTNode *parse_program(void) {
    struct ASTNode *program = new_node(NODE_PROGRAM);
    program->program.functions = allocate(
        MAX_FUNCTIONS * sizeof(struct ASTNode *));
    program->program.count = 0;

    while (token.type != TOK_EOF) {
        if (program->program.count >= MAX_FUNCTIONS) {
            error("too many functions");
        }
        program->program.functions[program->program.count++] =
            parse_function();
    }

    return program;
}
