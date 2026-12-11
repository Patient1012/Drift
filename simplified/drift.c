/*
 * drift - a tiny compiler for the Drift Programming Language.
 *
 * This compiler turns Drift into x86-64 or
 * ARM64 assembly, which can then be assembled and linked with the system
 * toolchain.
 *
 * Supported language features:
 *   - types: i32, i16, f64 and signed char
 *   - arithmetic: + - * /
 *   - comparisons: < > == !=
 *   - integer, floating-point and character literals
 *   - local variables and assignment
 *   - if / else
 *   - while and for loops
 *   - functions, parameters, calls and recursion
 *
 * Usage:
 *    drift [-arch x86_64|arm64] [-macos] program.mc
 *
 * The assembly is written to standard output.
 */

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

/* ================================================================
 * LIMITS
 * ================================================================ */

#define MAX_NAME 64
#define MAX_FUNCTIONS 64
#define MAX_PARAMETERS 8
#define MAX_ARGUMENTS 8
#define MAX_STATEMENTS 128
#define MAX_LOCALS 128
#define STACK_ALIGNMENT 16

/* ================================================================
 * TOKENS
 * ================================================================ */

typedef enum {
    /* types */
    // integer types
    TOK_I8,
    TOK_I16,
    TOK_I32,
    TOK_I64,

    // floating point types
    TOK_F32,
    TOK_F64,

    // other types
    TOK_STR,
    TOK_CHAR,

    /* keywords */
    TOK_IF,
    TOK_ELSE,
    TOK_WHILE,
    TOK_FOR,
    TOK_RETURN,
    TOK_BOOL,
    TOK_TRUE,
    TOK_FALSE,

    /* literals */
    TOK_IDENT,  // name of the type "identifier"
    TOK_NUM,
    TOK_FNUM,
    TOK_CHARLIT,

    /* arithmetic */
    TOK_PLUS,
    TOK_MINUS,
    TOK_STAR,
    TOK_SLASH,

    /* comparison */
    TOK_LT,
    TOK_GT,
    TOK_EQ,
    TOK_NEQ,

    /* punctuation */
    TOK_ASSIGN,
    TOK_LPAREN,
    TOK_RPAREN,
    TOK_LBRACE,
    TOK_RBRACE,
    TOK_SEMI,
    TOK_COMMA,

    TOK_EOF
} TokenType;

/*
 * A token is the smallest meaningful piece of source text.
 *
 * The lexer produces one token at a time. The parser only ever looks at
 * the current `token` global and calls next_token() to advance.
 *
 * Example token for the source text `return 42;`:
 *
 *     type  = TOK_RETURN, name = "return", value = 0,  line = 1
 *     type  = TOK_NUM,    name = "42",     value = 42, line = 1
 *     type  = TOK_SEMI,   name = ";",      value = 0,  line = 1
 */
typedef struct {
    TokenType type;             /* what kind of token this is */
    char name[MAX_NAME];        /* text of the token, for errors */
    int value;                  /* integer value, for TOK_NUM/TOK_CHARLIT */
    double double_value;        /* value of a TOK_FNUM literal */
    int line;                   /* source line where it appeared */
} Token;

/*
 * The types  drift can store and pass around.
 *
 * i16 and char are signed: they are sign-extended when loaded and truncated
 * when stored, while arithmetic is performed at 32 bits. f64 uses 8-byte
 * slots and IEEE double-precision operations.
 */
typedef enum {
    TYPE_I8,
    TYPE_I16,
    TYPE_I32,
    TYPE_CHAR,
    TYPE_BOOL,
    TYPE_F64
} Type;

static int is_float_type(Type type) {
    return type == TYPE_F64;
}

static int type_size(Type type) {
    return is_float_type(type) ? 8 : 4;
}

static const char *type_name(Type type) {
    switch (type) {
    case TYPE_I8:   return "i8";
    case TYPE_I32:  return "i32";
    case TYPE_I16:  return "i16";
    case TYPE_CHAR: return "char";
    case TYPE_BOOL: return "bool";
    case TYPE_F64:  return "f64";
    }
    return "unknown type";
}

static Type parse_type(void);

/* ================================================================
 * ABSTRACT SYNTAX TREE
 *
 * The parser turns tokens into a tree. Each node in the tree is one
 * "thing" in the program: a function, a statement, a number, and so on.
 *
 * For example, this function:
 *
 *     int add(int a, int b) {
 *         return a + b;
 *     }
 *
 * becomes roughly this tree:
 *
 *     NODE_FUNCTION "add"
 *       parameters: "a", "b"
 *       body -> NODE_BLOCK
 *                 statements[0] -> NODE_RETURN
 *                                     expression -> NODE_BINARY "+"
 *                                                     left  -> NODE_IDENTIFIER "a"
 *                                                     right -> NODE_IDENTIFIER "b"
 *
 * The code generator later walks that same tree and emits assembly.
 * ================================================================ */

/*
 * Every node has exactly one of these types. The type tells the rest of
 * the compiler which member of the union (see below) is valid.
 */
typedef enum {
    NODE_PROGRAM,               /* the whole file: a list of functions */
    NODE_FUNCTION,              /* i32 name(params) { body } */
    NODE_BLOCK,                 /* { statements... } */
    NODE_RETURN,                /* return expression; */
    NODE_IF,                    /* if (condition) { ... } else { ... } */
    NODE_WHILE,                 /* while (condition) { ... } */
    NODE_FOR,                   /* for (init; condition; update) { ... } */
    NODE_VAR_DECL,              /* i32 name = expression; */
    NODE_ASSIGN,                /* name = expression; */
    NODE_BINARY,                /* left op right */
    NODE_CALL,                  /* name(arguments...) */
    NODE_NUMBER,                /* an integer or character literal */
    NODE_FNUMBER,               /* a floating-point literal such as 1.5 */
    NODE_IDENTIFIER,            /* a variable name such as x */
    NODE_EXPRESSION_STATEMENT   /* expression; (for example a call) */
} NodeType;

typedef struct ASTNode ASTNode;

struct ASTNode {
    /*
     * These two fields are present on every node. The compiler reads
     * `type` first, then uses the matching union member below.
     */
    NodeType type;
    int line;                   /* source line, used in error messages */

    /*
     * A union means all of these structs share the same memory. A node is
     * only one kind at a time, so it only needs space for one of them.
     *
     * After creating a NODE_NUMBER, for example, only `.number` is valid.
     * Reading `.call` from that node would be a bug.
     */
    union {
        /*
         * NODE_PROGRAM
         * The top of the tree. `functions` points to an array of
         * NODE_FUNCTION pointers. `count` is how many are in the array.
         */
        struct {
            ASTNode **functions;
            int count;
        } program;

        /*
         * NODE_FUNCTION
         * name            - function name, copied out of the token
         * parameters      - up to MAX_PARAMETERS parameter names
         * parameter_types - type of each parameter
         * return_type     - type returned by this function
         * body            - a NODE_BLOCK holding the statements
         */
        struct {
            char name[MAX_NAME];
            char parameters[MAX_PARAMETERS][MAX_NAME];
            Type parameter_types[MAX_PARAMETERS];
            Type return_type;
            int parameter_count;
            ASTNode *body;
        } function;

        /*
         * NODE_BLOCK
         * An ordered list of statements. Used for a function body and for
         * each branch of an if/else.
         */
        struct {
            ASTNode **statements;
            int count;
        } block;

        /*
         * NODE_RETURN
         * The expression after `return`, before the semicolon.
         */
        struct {
            ASTNode *expression;
        } return_statement;

        /*
         * NODE_IF
         * `else_body` is NULL when there is no else branch. Both branches
         * are NODE_BLOCK nodes.
         */
        struct {
            ASTNode *condition;
            ASTNode *then_body;
            ASTNode *else_body;
        } if_statement;

        /*
         * NODE_WHILE
         * `condition` is evaluated before each iteration; `body` is a
         * NODE_BLOCK that runs while the condition is true.
         */
        struct {
            ASTNode *condition;
            ASTNode *body;
        } while_statement;

        /*
         * NODE_FOR
         * `initializer` is a NODE_VAR_DECL declaring the loop counter.
         * The type is optional: when omitted it defaults to i32.
         * `condition` and `update` are expressions, `body` is a NODE_BLOCK.
         */
        struct {
            ASTNode *initializer;
            ASTNode *condition;
            ASTNode *update;
            ASTNode *body;
        } for_statement;

        /*
         * NODE_VAR_DECL
         * `initializer` is NULL for `i32 x;` and points to an expression
         * for `i32 x = 10;`. `type` controls the load/store width.
         */
        struct {
            char name[MAX_NAME];
            Type type;
            ASTNode *initializer;
        } var_decl;

        /*
         * NODE_ASSIGN
         * The variable name on the left and the expression on the right.
         */
        struct {
            char name[MAX_NAME];
            ASTNode *expression;
        } assign;

        /*
         * NODE_BINARY
         * `op` is a TokenType such as TOK_PLUS or TOK_LT. `left` and
         * `right` are the operands, which may themselves be binary nodes.
         */
        struct {
            TokenType op;
            ASTNode *left;
            ASTNode *right;
        } binary;

        /*
         * NODE_CALL
         * A function name and an array of argument expressions.
         */
        struct {
            char name[MAX_NAME];
            ASTNode **arguments;
            int argument_count;
        } call;

        /*
         * NODE_NUMBER
         * The value of an integer or character literal.
         */
        struct {
            int value;
        } number;

        /*
         * NODE_FNUMBER
         * The value of a floating-point literal. Constants are collected in
         * a pool and emitted into the assembly's data section.
         */
        struct {
            double value;
        } float_number;

        /*
         * NODE_IDENTIFIER
         * A variable name being read, e.g. the `x` in `return x;`.
         */
        struct {
            char name[MAX_NAME];
        } identifier;

        /*
         * NODE_EXPRESSION_STATEMENT
         * An expression followed by a semicolon, e.g. `add(1, 2);`.
         * The result is discarded.
         */
        struct {
            ASTNode *expression;
        } expression_statement;
    };
};

/* ================================================================
 * GLOBAL COMPILER STATE
 * ================================================================ */

/*
 * The whole source file is read into memory once. `source_position` is
 * the lexer's current character index into that buffer.
 */
static const char *source;
static int source_position;
static int current_line = 1;
static Token token;             /* the token the parser is looking at now */

static int next_label_id;       /* used to make unique .L0, .L1, ... labels */
static int target_is_macos;     /* changes whether symbols get a "_" prefix */
static FILE *output;            /* where generated assembly is written */

/*
 * One local variable in the current function. `offset` is the distance
 * below rbp (x86-64) or x29 (ARM64) where the variable is stored.
 *
 * For example, offset 4 means the variable lives at [rbp-4].
 */
typedef struct {
    char name[MAX_NAME];
    Type type;
    int offset;
} Local;

static Local locals[MAX_LOCALS];
static int local_count;         /* how many locals are currently registered */
static int frame_size;          /* bytes needed for locals, before alignment */

/* The whole parsed program, used to look up function signatures. */
static ASTNode *program_root;

/*
 * Floating-point literals cannot be encoded as immediate operands, so they
 * are gathered here and emitted once as constants after the functions.
 */
#define MAX_FLOAT_LITERALS 128

/* Defined in the errors section below. */
static void error(const char *format, ...);

static double float_literals[MAX_FLOAT_LITERALS];
static int float_literal_count;

static int add_float_literal(double value) {
    int i;

    for (i = 0; i < float_literal_count; i++) {
        if (float_literals[i] == value) {
            return i;
        }
    }

    if (float_literal_count >= MAX_FLOAT_LITERALS) {
        error("too many floating-point literals");
    }

    float_literals[float_literal_count] = value;
    return float_literal_count++;
}

static const char *float_label(int index) {
    static char buffer[32];
    snprintf(buffer, sizeof(buffer), ".Lfloat%d", index);
    return buffer;
}

/* ================================================================
 * ERRORS AND MEMORY
 * ================================================================ */

static void error(const char *format, ...) {
    va_list arguments;

    fprintf(stderr, "minicc:%d: error: ", current_line);
    va_start(arguments, format);
    vfprintf(stderr, format, arguments);
    va_end(arguments);
    fprintf(stderr, "\n");
    exit(1);
}

static void *allocate(size_t size) {
    void *memory = calloc(1, size);
    if (!memory) {
        fprintf(stderr, "minicc: out of memory\n");
        exit(1);
    }
    return memory;
}

/* ================================================================
 * LEXER
 * ================================================================ */

/*
 * Move past spaces, tabs, newlines and // comments. Newlines are counted
 * so later error messages can point at the right line.
 */
static void skip_whitespace(void) {
    for (;;) {
        if (source[source_position] == '\n') {
            current_line++;
            source_position++;
        } else if (isspace((unsigned char)source[source_position])) {
            source_position++;
        } else if (source[source_position] == '/' &&
                   source[source_position + 1] == '/') {
            while (source[source_position] &&
                   source[source_position] != '\n') {
                source_position++;
            }
        } else {
            return;
        }
    }
}

/*
 * Read the next token from the source and store it in the global `token`.
 * This is the only function that advances through the source text.
 */
static void next_token(void) {
    skip_whitespace();
    token.line = current_line;

    if (source[source_position] == '\0') {
        token.type = TOK_EOF;
        strcpy(token.name, "EOF");
        return;
    }

    /*
     * Numeric literal. A '.' or an exponent makes it a floating-point
     * literal; otherwise it is built digit by digit as an integer.
     */
    if (isdigit((int8_t)source[source_position]) ||
        (source[source_position] == '.' &&
         isdigit((int8_t)source[source_position + 1]))) {
        int end = source_position;

        while (isdigit((int8_t)source[end])) {
            end++;
        }

        if (source[end] == '.' || source[end] == 'e' || source[end] == 'E') {
            char *after;
            token.type = TOK_FNUM;
            token.double_value = strtod(source + source_position, &after);
            snprintf(token.name, MAX_NAME, "%g", token.double_value);
            source_position = (int)(after - source);
            return;
        }

        token.type = TOK_NUM;
        token.value = 0;
        while (isdigit((int8_t)source[source_position])) {
            /* '7' - '0' is the integer 7. */
            token.value = token.value * 10 + (source[source_position] - '0');
            source_position++;
        }
        snprintf(token.name, MAX_NAME, "%d", token.value);
        return;
    }

    /* C-style character literal, including a few simple escapes. */
    if (source[source_position] == '\'') {
        int value;

        source_position++;
        if (source[source_position] == '\\') {
            source_position++;
            switch (source[source_position++]) {
            case 'n': value = '\n'; break;
            case 't': value = '\t'; break;
            case 'r': value = '\r'; break;
            case '0': value = '\0'; break;
            case '\\': value = '\\'; break;
            case '\'': value = '\''; break;
            case '"': value = '"'; break;
            default:
                error("unknown escape sequence in character literal");
                return;
            }
        } else {
            value = (int8_t)source[source_position++];
        }

        if (source[source_position] != '\'') {
            error("unterminated character literal");
        }
        source_position++;

        token.type = TOK_CHARLIT;
        token.value = value;
        snprintf(token.name, MAX_NAME, "'%c'", value ? value : ' ');
        return;
    }

    /*
     * Identifier or keyword. Read the whole word first, then decide
     * whether it is a reserved word or an ordinary name.
     */
    if (isalpha((int8_t)source[source_position]) ||
        source[source_position] == '_') {
        int start = source_position;
        int length;

        while (isalnum((int8_t)source[source_position]) ||
               source[source_position] == '_') {
            source_position++;
        }

        length = source_position - start;
        if (length >= MAX_NAME) {
            length = MAX_NAME - 1;
        }
        memcpy(token.name, source + start, length);
        token.name[length] = '\0';

        if (strcmp(token.name, "i8") == 0) {
            token.type = TOK_I8;
        } else if (strcmp(token.name, "i16") == 0) {
            token.type = TOK_I16;
        } else if (strcmp(token.name, "i32") == 0) {
            token.type = TOK_I32;
        } else if (strcmp(token.name, "i64") == 0) {
            token.type = TOK_I64;
        } else if (strcmp(token.name, "f32") == 0) {
            token.type = TOK_F32;
        } else if (strcmp(token.name, "f64") == 0) {
            token.type = TOK_F64;
        } else if (strcmp(token.name, "str") == 0) {
            token.type = TOK_STR;
        } else if (strcmp(token.name, "char") == 0) {
            token.type = TOK_CHAR;
        } else if (strcmp(token.name, "if") == 0) {
            token.type = TOK_IF;
        } else if (strcmp(token.name, "else") == 0) {
            token.type = TOK_ELSE;
        } else if (strcmp(token.name, "return") == 0) {
            token.type = TOK_RETURN;
        } else if (strcmp(token.name, "while") == 0) {
            token.type = TOK_WHILE;
        } else if (strcmp(token.name, "for") == 0) {
            token.type = TOK_FOR;
        } else if (strcmp(token.name, "bool") == 0) {
            token.type = TOK_BOOL;
        } else if (strcmp(token.name, "true") == 0) {
            token.type = TOK_TRUE;
        } else if (strcmp(token.name, "false") == 0) {
            token.type = TOK_FALSE;
        } else {
            token.type = TOK_IDENT;
        }
        return;
    }

    /*
     * Two-character operators must be checked before single-character
     * ones, otherwise "==" would become "=" followed by "=".
     */
    if (source[source_position] == '=' &&
        source[source_position + 1] == '=') {
        token.type = TOK_EQ;
        strcpy(token.name, "==");
        source_position += 2;
        return;
    }

    if (source[source_position] == '!' &&
        source[source_position + 1] == '=') {
        token.type = TOK_NEQ;
        strcpy(token.name, "!=");
        source_position += 2;
        return;
    }

    /* Everything else is a single-character token such as + or ; */
    {
        char character = source[source_position++];
        token.name[0] = character;
        token.name[1] = '\0';

        switch (character) {
        case '+': token.type = TOK_PLUS;   return;
        case '-': token.type = TOK_MINUS;  return;
        case '*': token.type = TOK_STAR;   return;
        case '/': token.type = TOK_SLASH;  return;
        case '<': token.type = TOK_LT;     return;
        case '>': token.type = TOK_GT;     return;
        case '=': token.type = TOK_ASSIGN; return;
        case '(': token.type = TOK_LPAREN; return;
        case ')': token.type = TOK_RPAREN; return;
        case '{': token.type = TOK_LBRACE; return;
        case '}': token.type = TOK_RBRACE; return;
        case ';': token.type = TOK_SEMI;   return;
        case ',': token.type = TOK_COMMA;  return;
        default:
            error("unexpected character '%c'", character);
        }
    }
}

static const char *token_type_name(TokenType type) {
    switch (type) {
    case TOK_I8:     return "i8";
    case TOK_I16:    return "i16";
    case TOK_I32:    return "i32";
    case TOK_I64:    return "i64";
    case TOK_F32:    return "f32";
    case TOK_F64:    return "f64";
    case TOK_STR:    return "str";
    case TOK_CHAR:   return "char";
    case TOK_BOOL:   return "bool";
    case TOK_TRUE:   return "true";
    case TOK_FALSE:  return "false";
    case TOK_IF:     return "if";
    case TOK_ELSE:   return "else";
    case TOK_WHILE:  return "while";
    case TOK_FOR:    return "for";
    case TOK_RETURN: return "return";
    case TOK_IDENT:  return "identifier";
    case TOK_NUM:    return "number";
    case TOK_FNUM:   return "floating-point number";
    case TOK_CHARLIT: return "character literal";
    case TOK_PLUS:   return "+";
    case TOK_MINUS:  return "-";
    case TOK_STAR:   return "*";
    case TOK_SLASH:  return "/";
    case TOK_LT:     return "<";
    case TOK_GT:     return ">";
    case TOK_EQ:     return "==";
    case TOK_NEQ:    return "!=";
    case TOK_ASSIGN: return "=";
    case TOK_LPAREN: return "(";
    case TOK_RPAREN: return ")";
    case TOK_LBRACE: return "{";
    case TOK_RBRACE: return "}";
    case TOK_SEMI:   return ";";
    case TOK_COMMA:  return ",";
    case TOK_EOF:    return "end of file";
    }
    return "unknown token";
}

/*
 * Require the current token to have a particular type, then advance.
 * This keeps parser functions short: expect(TOK_SEMI) means "there must
 * be a semicolon here".
 */
static void expect(TokenType type) {
    if (token.type != type) {
        error("expected '%s' but found '%s'",
              token_type_name(type), token.name);
    }
    next_token();
}

/*
 * The parser sometimes needs to look one token ahead and then rewind.
 * Saving the lexer state is enough because the lexer has no other state.
 */
typedef struct {
    int position;
    int line;
    Token token;
} LexerState;

static LexerState save_lexer(void) {
    LexerState state;
    state.position = source_position;
    state.line = current_line;
    state.token = token;
    return state;
}

static void restore_lexer(LexerState state) {
    source_position = state.position;
    current_line = state.line;
    token = state.token;
}

/* ================================================================
 * AST CONSTRUCTION
 * ================================================================ */

/*
 * Create an empty node of the given type. allocate() zeroes the memory,
 * so pointer fields start as NULL and count fields start as 0. The parser
 * fills in only the union member that belongs to this node type.
 */
static ASTNode *new_node(NodeType type) {
    ASTNode *node = allocate(sizeof(ASTNode));
    node->type = type;
    node->line = token.line;
    return node;
}

/* ================================================================
 * PARSER
 *
 * Each function parses one level of the grammar. Lower-precedence
 * functions call higher-precedence ones, which is the usual shape of a
 * recursive-descent parser.
 *
 * The call chain for an expression is:
 *
 *     parse_expression   (comparisons: < > == !=)
 *       parse_addition   (+ -)
 *         parse_multiplication (* /)
 *           parse_unary    (-x)
 *             parse_primary (numbers, names, calls, parentheses)
 *
 * This ordering is what makes `1 + 2 * 3` mean `1 + (2 * 3)`.
 * ================================================================ */

static ASTNode *parse_expression(void);
static ASTNode *parse_statement(void);

/*
 * Return true when the token is one of the type keywords that can start
 * a declaration.
 */
static int is_type_token(TokenType type) {
    return type == TOK_I8 || type == TOK_I16 || type == TOK_I32 ||
           type == TOK_I64 || type == TOK_F32 || type == TOK_F64 ||
           type == TOK_CHAR || type == TOK_BOOL || type == TOK_STR;
}

/*
 * Read a type keyword and advance past it. Only the types implemented by
 * both backends are accepted; the others are reported as future work.
 */
static Type parse_type(void) {
    Type type = TYPE_I32;

    switch (token.type) {
    case TOK_I8:   type = TYPE_I8; break;
    case TOK_I32:  type = TYPE_I32; break;
    case TOK_I16:  type = TYPE_I16; break;
    case TOK_CHAR: type = TYPE_CHAR; break;
    case TOK_BOOL: type = TYPE_BOOL; break;
    case TOK_F64:  type = TYPE_F64; break;
    case TOK_I64:
    case TOK_F32:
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

static ASTNode *parse_primary(void) {
    /* A number is already a complete expression. */
    if (token.type == TOK_NUM) {
        ASTNode *node = new_node(NODE_NUMBER);
        node->number.value = token.value;
        next_token();
        return node;
    }

    if (token.type == TOK_FNUM) {
        ASTNode *node = new_node(NODE_FNUMBER);
        node->float_number.value = token.double_value;
        next_token();
        return node;
    }

    if (token.type == TOK_CHARLIT) {
        ASTNode *node = new_node(NODE_NUMBER);
        node->number.value = token.value;
        next_token();
        return node;
    }

    if (token.type == TOK_TRUE) {
        ASTNode *node = new_node(NODE_NUMBER);
        node->number.value = 1;
        next_token();
        return node;
    }

    if (token.type == TOK_FALSE) {
        ASTNode *node = new_node(NODE_NUMBER);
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
            ASTNode *node;
            next_token();

            node = new_node(NODE_CALL);
            strcpy(node->call.name, name);
            node->call.arguments = allocate(
                MAX_ARGUMENTS * sizeof(ASTNode *));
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
            ASTNode *node = new_node(NODE_IDENTIFIER);
            strcpy(node->identifier.name, name);
            return node;
        }
    }

    /* Parentheses just group a smaller expression. */
    if (token.type == TOK_LPAREN) {
        ASTNode *node;
        next_token();
        node = parse_expression();
        expect(TOK_RPAREN);
        return node;
    }

    error("unexpected '%s' in expression", token.name);
    return NULL;
}

/* Unary minus is represented as "0 - value". This keeps the AST small. */
static ASTNode *parse_unary(void) {
    if (token.type == TOK_MINUS) {
        ASTNode *node;
        next_token();

        node = new_node(NODE_BINARY);
        node->binary.op = TOK_MINUS;
        node->binary.left = new_node(NODE_NUMBER);
        node->binary.left->number.value = 0;
        node->binary.right = parse_primary();
        return node;
    }

    return parse_primary();
}

/* * and / bind more tightly than + and -. */
static ASTNode *parse_multiplication(void) {
    ASTNode *left = parse_unary();

    while (token.type == TOK_STAR || token.type == TOK_SLASH) {
        ASTNode *node = new_node(NODE_BINARY);
        node->binary.op = token.type;
        next_token();
        node->binary.left = left;
        node->binary.right = parse_unary();
        left = node;
    }

    return left;
}

/* + and - bind less tightly than * and /. */
static ASTNode *parse_addition(void) {
    ASTNode *left = parse_multiplication();

    while (token.type == TOK_PLUS || token.type == TOK_MINUS) {
        ASTNode *node = new_node(NODE_BINARY);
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
static ASTNode *parse_expression(void) {
    ASTNode *left = parse_addition();

    while (token.type == TOK_LT || token.type == TOK_GT ||
           token.type == TOK_EQ || token.type == TOK_NEQ) {
        ASTNode *node = new_node(NODE_BINARY);
        node->binary.op = token.type;
        next_token();
        node->binary.left = left;
        node->binary.right = parse_addition();
        left = node;
    }

    return left;
}

/*
 * Parse statements until the matching '}'. The caller has already
 * consumed the opening '{' and will consume the closing '}'.
 */
static ASTNode *parse_block(void) {
    ASTNode *block = new_node(NODE_BLOCK);
    block->block.statements = allocate(
        MAX_STATEMENTS * sizeof(ASTNode *));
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
 * A statement is one complete action: return, if, a variable declaration,
 * an assignment, or an expression followed by a semicolon.
 */
static ASTNode *parse_statement(void) {
    if (token.type == TOK_RETURN) {
        ASTNode *node;
        next_token();

        node = new_node(NODE_RETURN);
        node->return_statement.expression = parse_expression();
        expect(TOK_SEMI);
        return node;
    }

    if (token.type == TOK_IF) {
        ASTNode *node;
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

    if (token.type == TOK_FOR) {
        ASTNode *node;
        ASTNode *initializer = NULL;
        next_token();

        node = new_node(NODE_FOR);
        expect(TOK_LPAREN);

        /* Initializer: declare the loop counter. The type is optional;
         * `for (i = 0; ...)` defaults to i32, while
         * `for (i32 i = 0; ...)` uses the written type. */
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
            ASTNode *update = NULL;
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
                ASTNode *expression = parse_expression();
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

    if (token.type == TOK_WHILE) {
        ASTNode *node;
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

    if (token.type == TOK_I32 || token.type == TOK_I16 || token.type == TOK_I8 ||
        token.type == TOK_CHAR || token.type == TOK_F64 || token.type == TOK_BOOL) {
        ASTNode *node;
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
            ASTNode *node;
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
        ASTNode *node = new_node(NODE_EXPRESSION_STATEMENT);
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
static ASTNode *parse_function(void) {
    ASTNode *node;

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
 * A MiniC file is just a list of functions until end of file.
 */
static ASTNode *parse_program(void) {
    ASTNode *program = new_node(NODE_PROGRAM);
    program->program.functions = allocate(
        MAX_FUNCTIONS * sizeof(ASTNode *));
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

/* ================================================================
 * SHARED CODE-GENERATION HELPERS
 * ================================================================ */

/*
 * Print one line of assembly. The variadic arguments are forwarded to
 * vfprintf, which is why vfprintf is needed here.
 */
static void emit(const char *format, ...) {
    va_list arguments;

    va_start(arguments, format);
    vfprintf(output, format, arguments);
    va_end(arguments);
    fputc('\n', output);
}

static int new_label(void) {
    return next_label_id++;
}

/* macOS expects an underscore in front of C symbol names. */
static const char *platform_symbol(const char *name) {
    static char buffer[128];

    if (!target_is_macos) {
        return name;
    }

    snprintf(buffer, sizeof(buffer), "_%s", name);
    return buffer;
}

/*
 * Look up a variable name in the current function's symbol table.
 * Returns the whole entry (its type and stack offset), or NULL.
 */
static Local *find_local(const char *name) {
    int i;

    for (i = 0; i < local_count; i++) {
        if (strcmp(locals[i].name, name) == 0) {
            return &locals[i];
        }
    }
    return NULL;
}

/*
 * Give a local variable the next slot on the stack and return its offset.
 * i32, i16 and char each use a 4-byte slot; f64 uses an 8-byte slot aligned
 * to 8 bytes. The total frame is aligned to 16 bytes later.
 */
static Local *add_local(const char *name, Type type) {
    int size = type_size(type);

    if (local_count >= MAX_LOCALS) {
        error("too many local variables");
    }

    frame_size = (frame_size + size - 1) & ~(size - 1);
    frame_size += size;
    strcpy(locals[local_count].name, name);
    locals[local_count].type = type;
    locals[local_count].offset = frame_size;
    local_count++;
    return &locals[local_count - 1];
}

/* Find a function declaration so its signature can be used at call sites. */
static ASTNode *find_function(const char *name) {
    int i;

    if (!program_root) {
        return NULL;
    }

    for (i = 0; i < program_root->program.count; i++) {
        ASTNode *function = program_root->program.functions[i];
        if (strcmp(function->function.name, name) == 0) {
            return function;
        }
    }
    return NULL;
}

static int is_comparison_op(TokenType op) {
    return op == TOK_LT || op == TOK_GT || op == TOK_EQ || op == TOK_NEQ;
}

static Type infer_type(ASTNode *node);
static Type binary_operand_type(ASTNode *node);

/*
 * Work out whether an expression produces a floating-point value. There is
 * no full type checker here; this handles literals, locals, calls and the
 * arithmetic/comparison combinations the backends need.
 */
static Type infer_type(ASTNode *node) {
    Local *local;
    ASTNode *function;

    switch (node->type) {
    case NODE_FNUMBER:
        return TYPE_F64;
    case NODE_NUMBER:
        return TYPE_I32;
    case NODE_IDENTIFIER:
        local = find_local(node->identifier.name);
        return local ? local->type : TYPE_I32;
    case NODE_CALL:
        function = find_function(node->call.name);
        return function ? function->function.return_type : TYPE_I32;
    case NODE_BINARY:
        if (is_comparison_op(node->binary.op)) {
            return TYPE_I32;
        }
        return binary_operand_type(node);
    default:
        return TYPE_I32;
    }
}

/* A binary operation uses doubles when either operand is a double. */
static Type binary_operand_type(ASTNode *node) {
    Type left = infer_type(node->binary.left);
    Type right = infer_type(node->binary.right);

    if (is_float_type(left) || is_float_type(right)) {
        return TYPE_F64;
    }
    return TYPE_I32;
}

/* The declared type of the n-th argument of a call, or i32 if unknown. */
static Type call_argument_type(ASTNode *call, int index) {
    ASTNode *function = find_function(call->call.name);

    if (!function || index >= function->function.parameter_count) {
        return TYPE_I32;
    }
    return function->function.parameter_types[index];
}

/*
 * Walk a function body and count every local variable before generating
 * any code.
 *
 * This is a small tree traversal. It only needs to look inside blocks and
 * if/else branches, because those are the only places a declaration can
 * appear in MiniC.
 */
static void scan_locals(ASTNode *node) {
    int i;

    if (!node) {
        return;
    }

    if (node->type == NODE_VAR_DECL) {
        add_local(node->var_decl.name, node->var_decl.type);
    } else if (node->type == NODE_IF) {
        scan_locals(node->if_statement.then_body);
        scan_locals(node->if_statement.else_body);
    } else if (node->type == NODE_WHILE) {
        scan_locals(node->while_statement.body);
    } else if (node->type == NODE_FOR) {
        scan_locals(node->for_statement.initializer);
        scan_locals(node->for_statement.body);
    } else if (node->type == NODE_BLOCK) {
        for (i = 0; i < node->block.count; i++) {
            scan_locals(node->block.statements[i]);
        }
    }
}

/*
 * Work out how much stack space a function needs.
 *
 * We scan the body once to reserve space for every local, then reset the
 * symbol table so the code generator can build it again in the same order.
 *
 * The stack pointer must stay 16-byte aligned, so the size is rounded up:
 * 12 bytes becomes 16, 20 bytes becomes 32, and so on.
 */
static int prepare_frame(ASTNode *function) {
    int i;
    int aligned_size;

    local_count = 0;
    frame_size = 0;

    for (i = 0; i < function->function.parameter_count; i++) {
        add_local(function->function.parameters[i],
                  function->function.parameter_types[i]);
    }

    scan_locals(function->function.body);
    aligned_size =
        (frame_size + STACK_ALIGNMENT - 1) & ~(STACK_ALIGNMENT - 1);

    local_count = 0;
    frame_size = 0;

    for (i = 0; i < function->function.parameter_count; i++) {
        add_local(function->function.parameters[i],
                  function->function.parameter_types[i]);
    }

    return aligned_size;
}

/* ================================================================
 * x86-64 CODE GENERATOR
 * ================================================================ */

static void generate_x86_expression(ASTNode *node, Type wanted);
static void generate_x86_statement(ASTNode *node);

/* The return type of the function currently being emitted. */
static Type current_return_type;

/* Integer results live in eax; double results live in xmm0. */
static void emit_x86_convert_result(int result_is_float, Type wanted) {
    if (result_is_float == is_float_type(wanted)) {
        return;
    }

    if (is_float_type(wanted)) {
        emit("    cvtsi2sd xmm0, eax");
    } else {
        emit("    cvttsd2si eax, xmm0");
    }
}

/* Load a local into eax (or xmm0 for f64), sign-extending narrow types. */
static void emit_x86_load_local(Local *local, Type wanted) {
    switch (local->type) {
    case TYPE_F64:
        emit("    movsd   xmm0, QWORD PTR [rbp-%d]", local->offset);
        break;
    case TYPE_I16:
        emit("    movsx   eax, WORD PTR [rbp-%d]", local->offset);
        break;
    case TYPE_CHAR:
        emit("    movsx   eax, BYTE PTR [rbp-%d]", local->offset);
        break;
    default:
        emit("    mov     eax, DWORD PTR [rbp-%d]", local->offset);
        break;
    }

    emit_x86_convert_result(local->type == TYPE_F64, wanted);
}

/* Store the low bits of eax/xmm0 according to the variable's type. */
static void emit_x86_store_local(Local *local) {
    switch (local->type) {
    case TYPE_F64:
        emit("    movsd   QWORD PTR [rbp-%d], xmm0", local->offset);
        break;
    case TYPE_I8:
         emit("   mov     BYTE PTR  [rbp-%d], al", local->offset);
         break;
    case TYPE_I16:
        emit("    mov     WORD PTR [rbp-%d], ax", local->offset);
        break;
    case TYPE_CHAR:
        emit("    mov     BYTE PTR [rbp-%d], al", local->offset);
        break;
    default:
        emit("    mov     DWORD PTR [rbp-%d], eax", local->offset);
        break;
    }
}

/*
 * Double comparisons use ucomisd. The parity flag marks unordered (NaN)
 * results, so equality excludes it and inequality includes it.
 */
static void emit_x86_float_compare(TokenType op) {
    emit("    ucomisd xmm0, xmm1");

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
 * Generate an expression, leaving the result in eax for integer types or
 * xmm0 for f64. `wanted` lets literals and integer variables adapt to a
 * floating-point context, e.g. `f64 x = 1 + 2.5;`.
 */
static void generate_x86_expression(ASTNode *node, Type wanted) {
    switch (node->type) {
    case NODE_NUMBER:
        emit("    mov     eax, %d", node->number.value);
        emit_x86_convert_result(0, wanted);
        break;

    case NODE_FNUMBER:
        emit("    movsd   xmm0, QWORD PTR [rip + %s]",
             float_label(add_float_literal(node->float_number.value)));
        emit_x86_convert_result(1, wanted);
        break;

    case NODE_IDENTIFIER: {
        Local *local = find_local(node->identifier.name);
        if (!local) {
            error("undefined variable '%s'", node->identifier.name);
        }
        emit_x86_load_local(local, wanted);
        break;
    }

    case NODE_BINARY: {
        Type operand_type = binary_operand_type(node);
        int operands_are_float = is_float_type(operand_type);
        int result_is_float;

        /*
         * Evaluate left, save it, evaluate right, then bring left back.
         * Floating-point values are saved as eight bytes on the stack.
         */
        generate_x86_expression(node->binary.left, operand_type);
        if (operands_are_float) {
            emit("    sub     rsp, 8");
            emit("    movsd   QWORD PTR [rsp], xmm0");
        } else {
            emit("    push    rax");
        }

        generate_x86_expression(node->binary.right, operand_type);
        if (operands_are_float) {
            /* Keep right in xmm1 and restore left into xmm0. */
            emit("    movsd   xmm1, xmm0");
            emit("    movsd   xmm0, QWORD PTR [rsp]");
            emit("    add     rsp, 8");
        } else {
            emit("    mov     ecx, eax");
            emit("    pop     rax");
        }

        if (is_comparison_op(node->binary.op)) {
            if (operands_are_float) {
                emit_x86_float_compare(node->binary.op);
            } else {
                switch (node->binary.op) {
                case TOK_LT:
                    emit("    cmp     eax, ecx");
                    emit("    setl    al");
                    emit("    movzx   eax, al");
                    break;
                case TOK_GT:
                    emit("    cmp     eax, ecx");
                    emit("    setg    al");
                    emit("    movzx   eax, al");
                    break;
                case TOK_EQ:
                    emit("    cmp     eax, ecx");
                    emit("    sete    al");
                    emit("    movzx   eax, al");
                    break;
                case TOK_NEQ:
                    emit("    cmp     eax, ecx");
                    emit("    setne   al");
                    emit("    movzx   eax, al");
                    break;
                default:
                    error("unknown comparison operator");
                }
            }
            result_is_float = 0;
        } else {
            switch (node->binary.op) {
            case TOK_PLUS:
                if (operands_are_float) {
                    emit("    addsd   xmm0, xmm1");
                } else {
                    emit("    add     eax, ecx");
                }
                break;
            case TOK_MINUS:
                if (operands_are_float) {
                    emit("    subsd   xmm0, xmm1");
                } else {
                    emit("    sub     eax, ecx");
                }
                break;
            case TOK_STAR:
                if (operands_are_float) {
                    emit("    mulsd   xmm0, xmm1");
                } else {
                    emit("    imul    eax, ecx");
                }
                break;
            case TOK_SLASH:
                if (operands_are_float) {
                    emit("    divsd   xmm0, xmm1");
                } else {
                    emit("    cdq");
                    emit("    idiv    ecx");
                }
                break;
            default:
                error("unknown binary operator");
            }
            result_is_float = operands_are_float;
        }

        emit_x86_convert_result(result_is_float, wanted);
        break;
    }

    case NODE_CALL: {
        const char *integer_registers[] =
            {"rdi", "rsi", "rdx", "rcx", "r8", "r9"};
        ASTNode *function = find_function(node->call.name);
        Type return_type =
            function ? function->function.return_type : TYPE_I32;
        int integer_index = 0;
        int float_index = 0;
        int i;

        /*
         * System V uses separate register sequences for integers (rdi...)
         * and doubles (xmm0...). Generate in reverse, save each result on
         * the stack, then load the registers in argument order.
         */
        for (i = node->call.argument_count - 1; i >= 0; i--) {
            Type argument_type =
                call_argument_type(node, i);
            generate_x86_expression(node->call.arguments[i], argument_type);
            if (is_float_type(argument_type)) {
                emit("    sub     rsp, 8");
                emit("    movsd   QWORD PTR [rsp], xmm0");
            } else {
                emit("    push    rax");
            }
        }

        for (i = 0; i < node->call.argument_count; i++) {
            Type argument_type = call_argument_type(node, i);

            if (is_float_type(argument_type)) {
                if (float_index < 8) {
                    emit("    movsd   xmm%d, QWORD PTR [rsp]", float_index++);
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
        emit("    call    %s", platform_symbol(node->call.name));
        emit_x86_convert_result(is_float_type(return_type), wanted);
        break;
    }

    default:
        error("unexpected node in expression");
    }
}

static void generate_x86_statement(ASTNode *node) {
    int i;

    switch (node->type) {
    case NODE_RETURN:
        generate_x86_expression(node->return_statement.expression,
                                current_return_type);
        if (current_return_type == TYPE_I16) {
            emit("    movsx   eax, ax");
        } else if (current_return_type == TYPE_CHAR) {
            emit("    movsx   eax, al");
        } else if (current_return_type == TYPE_F64) {
            emit("    cvttsd2si eax, xmm0");
        }
        emit("    leave");
        emit("    ret");
        break;

    case NODE_VAR_DECL: {
        Local *local = add_local(node->var_decl.name, node->var_decl.type);
        if (node->var_decl.initializer) {
            generate_x86_expression(node->var_decl.initializer, local->type);
            emit_x86_store_local(local);
        }
        break;
    }

    case NODE_ASSIGN: {
        Local *local = find_local(node->assign.name);
        if (!local) {
            error("undefined variable '%s'", node->assign.name);
        }
        generate_x86_expression(node->assign.expression, local->type);
        emit_x86_store_local(local);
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

            for (i = 0; i < node->if_statement.else_body->block.count; i++) {
                generate_x86_statement(
                    node->if_statement.else_body->block.statements[i]);
            }
        }

        emit(".L%d:", end_label);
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

    case NODE_WHILE: {
        int start_label = new_label();
        int end_label = new_label();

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
        break;
    }

    case NODE_FOR: {
        int start_label = new_label();
        int end_label = new_label();

        generate_x86_statement(node->for_statement.initializer);

        emit(".L%d:", start_label);
        generate_x86_expression(node->for_statement.condition, TYPE_I32);
        emit("    test    eax, eax");
        emit("    je      .L%d", end_label);

        for (i = 0; i < node->for_statement.body->block.count; i++) {
            generate_x86_statement(
                node->for_statement.body->block.statements[i]);
        }

        generate_x86_statement(node->for_statement.update);
        emit("    jmp     .L%d", start_label);
        emit(".L%d:", end_label);
        break;
    }

    default:
        error("unexpected statement type");
    }
}

/*
 * Emit a complete function: label, prologue, body, and epilogue.
 *
 * Integer parameters use rdi/rsi/... (or their 16/8-bit forms for i16 and
 * char); double parameters use xmm0... . Narrow locals still get a 4-byte
 * stack slot, while f64 locals get an 8-byte slot.
 */
static void generate_x86_function(ASTNode *function) {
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
    if (!target_is_macos) {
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
                emit("    movsd   QWORD PTR [rbp-%d], xmm%d",
                     locals[i].offset, float_index++);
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
            default:
                emit("    mov     DWORD PTR [rbp-%d], %s",
                     locals[i].offset, integer_32[integer_index]);
                break;
            }
            integer_index++;
        }
    }

    for (i = 0; i < function->function.body->block.count; i++) {
        generate_x86_statement(function->function.body->block.statements[i]);
    }

    /* Functions without a return statement return 0. */
    emit("    xor     eax, eax");
    if (is_float_type(current_return_type)) {
        emit("    pxor    xmm0, xmm0");
    }
    emit("    leave");
    emit("    ret");
}

static void generate_x86_program(ASTNode *program) {
    int i;

    float_literal_count = 0;
    emit("    .intel_syntax noprefix");
    emit("    .text");

    for (i = 0; i < program->program.count; i++) {
        generate_x86_function(program->program.functions[i]);
    }

    if (float_literal_count > 0) {
        emit("");
        emit("    .section .rodata");
        emit("    .align 8");
        for (i = 0; i < float_literal_count; i++) {
            emit("%s:", float_label(i));
            emit("    .double %.17g", float_literals[i]);
        }
    }

    if (!target_is_macos) {
        emit("");
        emit("    .section .note.GNU-stack,\"\",@progbits");
    }
}

/* ================================================================
 * ARM64 CODE GENERATOR (AAPCS64)
 * ================================================================ */

static void generate_arm_expression(ASTNode *node, Type wanted);
static void generate_arm_statement(ASTNode *node);

/* Integer results live in w0; double results live in d0. */
static void emit_arm_convert_result(int result_is_float, Type wanted) {
    if (result_is_float == is_float_type(wanted)) {
        return;
    }

    if (is_float_type(wanted)) {
        emit("    scvtf   d0, w0");
    } else {
        emit("    fcvtzs  w0, d0");
    }
}

/* Load a local into w0 (or d0 for f64), sign-extending narrow types. */
static void emit_arm_load_local(Local *local, Type wanted) {
    switch (local->type) {
    case TYPE_F64:
        emit("    ldr     d0, [x29, #-%d]", local->offset);
        break;
    case TYPE_I16:
        emit("    ldrsh   w0, [x29, #-%d]", local->offset);
        break;
    case TYPE_I8:
         emit("    ldrsh  w0  [z29, #-%d]", local->offset);
         break;
    case TYPE_CHAR:
        emit("    ldrsb   w0, [x29, #-%d]", local->offset);
        break;
    default:
        emit("    ldr     w0, [x29, #-%d]", local->offset);
        break;
    }

    emit_arm_convert_result(local->type == TYPE_F64, wanted);
}

/* Store the low bits of w0/d0 according to the variable's type. */
static void emit_arm_store_local(Local *local) {
    switch (local->type) {
    case TYPE_F64:
        emit("    str     d0, [x29, #-%d]", local->offset);
        break;
    case TYPE_I16:
        emit("    strh    w0, [x29, #-%d]", local->offset);
        break;
    case TYPE_CHAR:
        emit("    strb    w0, [x29, #-%d]", local->offset);
        break;
    default:
        emit("    str     w0, [x29, #-%d]", local->offset);
        break;
    }
}

/*
 * ARM64 double comparisons. Two extra comparisons detect NaN operands so
 * that `x == x` is false and `x != x` is true, matching the x86 backend.
 */
static void emit_arm_float_compare(TokenType op) {
    emit("    fcmp    d0, d0");
    emit("    cset    w2, eq");
    emit("    fcmp    d1, d1");
    emit("    cset    w3, eq");
    emit("    and     w2, w2, w3");     /* 1 when neither operand is NaN */
    emit("    fcmp    d0, d1");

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

/*
 * ARM64 version of the expression generator. Integer results are left in
 * w0, double results in d0. The tree walk mirrors the x86-64 backend.
 */
static void generate_arm_expression(ASTNode *node, Type wanted) {
    switch (node->type) {
    case NODE_NUMBER:
        if (node->number.value >= 0 && node->number.value <= 65535) {
            emit("    mov     w0, #%d", node->number.value);
        } else {
            emit("    mov     w0, #%d", node->number.value & 0xFFFF);
            if (node->number.value >> 16) {
                emit("    movk    w0, #%d, lsl #16",
                     (node->number.value >> 16) & 0xFFFF);
            }
        }
        emit_arm_convert_result(0, wanted);
        break;

    case NODE_FNUMBER:
        emit("    ldr     d0, %s",
             float_label(add_float_literal(node->float_number.value)));
        emit_arm_convert_result(1, wanted);
        break;

    case NODE_IDENTIFIER: {
        Local *local = find_local(node->identifier.name);
        if (!local) {
            error("undefined variable '%s'", node->identifier.name);
        }
        emit_arm_load_local(local, wanted);
        break;
    }

    case NODE_BINARY: {
        Type operand_type = binary_operand_type(node);
        int operands_are_float = is_float_type(operand_type);
        int result_is_float;

        generate_arm_expression(node->binary.left, operand_type);
        if (operands_are_float) {
            emit("    str     d0, [sp, #-16]!");
        } else {
            emit("    str     w0, [sp, #-16]!");
        }

        generate_arm_expression(node->binary.right, operand_type);
        if (operands_are_float) {
            emit("    fmov    d1, d0");
            emit("    ldr     d0, [sp], #16");
        } else {
            emit("    mov     w1, w0");
            emit("    ldr     w0, [sp], #16");
        }

        if (is_comparison_op(node->binary.op)) {
            if (operands_are_float) {
                emit_arm_float_compare(node->binary.op);
            } else {
                emit("    cmp     w0, w1");
                switch (node->binary.op) {
                case TOK_LT: emit("    cset    w0, lt"); break;
                case TOK_GT: emit("    cset    w0, gt"); break;
                case TOK_EQ: emit("    cset    w0, eq"); break;
                case TOK_NEQ: emit("    cset    w0, ne"); break;
                default: error("unknown comparison operator");
                }
            }
            result_is_float = 0;
        } else {
            switch (node->binary.op) {
            case TOK_PLUS:
                emit(operands_are_float ? "    fadd    d0, d0, d1"
                                        : "    add     w0, w0, w1");
                break;
            case TOK_MINUS:
                emit(operands_are_float ? "    fsub    d0, d0, d1"
                                        : "    sub     w0, w0, w1");
                break;
            case TOK_STAR:
                emit(operands_are_float ? "    fmul    d0, d0, d1"
                                        : "    mul     w0, w0, w1");
                break;
            case TOK_SLASH:
                emit(operands_are_float ? "    fdiv    d0, d0, d1"
                                        : "    sdiv    w0, w0, w1");
                break;
            default:
                error("unknown binary operator");
            }
            result_is_float = operands_are_float;
        }

        emit_arm_convert_result(result_is_float, wanted);
        break;
    }

    case NODE_CALL: {
        /*
         * AAPCS64 uses separate register sequences for integers (w0-w7)
         * and doubles (d0-d7). Save results on the stack in reverse order,
         * then load them back in argument order.
         */
        ASTNode *function = find_function(node->call.name);
        Type return_type =
            function ? function->function.return_type : TYPE_I32;
        int integer_index = 0;
        int float_index = 0;
        int i;

        for (i = node->call.argument_count - 1; i >= 0; i--) {
            Type argument_type = call_argument_type(node, i);
            generate_arm_expression(node->call.arguments[i], argument_type);
            emit(is_float_type(argument_type)
                     ? "    str     d0, [sp, #-16]!"
                     : "    str     w0, [sp, #-16]!");
        }

        for (i = 0; i < node->call.argument_count; i++) {
            Type argument_type = call_argument_type(node, i);

            if (is_float_type(argument_type)) {
                if (float_index < 8) {
                    emit("    ldr     d%d, [sp], #16", float_index++);
                } else {
                    emit("    add     sp, sp, #16");
                }
            } else {
                if (integer_index < 8) {
                    emit("    ldr     w%d, [sp], #16", integer_index++);
                } else {
                    emit("    add     sp, sp, #16");
                }
            }
        }

        emit("    bl      %s", platform_symbol(node->call.name));
        emit_arm_convert_result(is_float_type(return_type), wanted);
        break;
    }

    default:
        error("unexpected node in expression");
    }
}

static void generate_arm_statement(ASTNode *node) {
    int i;

    switch (node->type) {
    case NODE_RETURN:
        generate_arm_expression(node->return_statement.expression,
                                current_return_type);
        if (current_return_type == TYPE_I16) {
            emit("    sxth    w0, w0");
        } else if (current_return_type == TYPE_CHAR) {
            emit("    sxtb    w0, w0");
        } else if (current_return_type == TYPE_F64) {
            emit("    fcvtzs  w0, d0");
        }
        emit("    mov     sp, x29");
        emit("    ldp     x29, x30, [sp], #16");
        emit("    ret");
        break;

    case NODE_VAR_DECL: {
        Local *local = add_local(node->var_decl.name, node->var_decl.type);
        if (node->var_decl.initializer) {
            generate_arm_expression(node->var_decl.initializer, local->type);
            emit_arm_store_local(local);
        }
        break;
    }

    case NODE_ASSIGN: {
        Local *local = find_local(node->assign.name);
        if (!local) {
            error("undefined variable '%s'", node->assign.name);
        }
        generate_arm_expression(node->assign.expression, local->type);
        emit_arm_store_local(local);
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

            for (i = 0; i < node->if_statement.else_body->block.count; i++) {
                generate_arm_statement(
                    node->if_statement.else_body->block.statements[i]);
            }
        }

        emit(".L%d:", end_label);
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

    case NODE_WHILE: {
        int start_label = new_label();
        int end_label = new_label();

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
        break;
    }

    case NODE_FOR: {
        int start_label = new_label();
        int end_label = new_label();

        generate_arm_statement(node->for_statement.initializer);

        emit(".L%d:", start_label);
        generate_arm_expression(node->for_statement.condition, TYPE_I32);
        emit("    cmp     w0, #0");
        emit("    b.eq    .L%d", end_label);

        for (i = 0; i < node->for_statement.body->block.count; i++) {
            generate_arm_statement(
                node->for_statement.body->block.statements[i]);
        }

        generate_arm_statement(node->for_statement.update);
        emit("    b       .L%d", start_label);
        emit(".L%d:", end_label);
        break;
    }

    default:
        error("unexpected statement type");
    }
}

/*
 * Emit a complete ARM64 function. x29 is the frame pointer and x30 is the
 * link register (return address), so the prologue saves both.
 */
static void generate_arm_function(ASTNode *function) {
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
                emit("    str     d%d, [x29, #-%d]",
                     float_index++, locals[i].offset);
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
            default:
                emit("    str     w%d, [x29, #-%d]",
                     integer_index, locals[i].offset);
                break;
            }
            integer_index++;
        }
    }

    for (i = 0; i < function->function.body->block.count; i++) {
        generate_arm_statement(function->function.body->block.statements[i]);
    }

    /* Functions without a return statement return 0. */
    emit("    mov     w0, #0");
    if (is_float_type(current_return_type)) {
        emit("    fmov    d0, xzr");
    }
    emit("    mov     sp, x29");
    emit("    ldp     x29, x30, [sp], #16");
    emit("    ret");
}

static void generate_arm_program(ASTNode *program) {
    int i;

    float_literal_count = 0;
    emit("    .text");

    for (i = 0; i < program->program.count; i++) {
        generate_arm_function(program->program.functions[i]);
    }

    if (float_literal_count > 0) {
        emit("");
        emit("    .align  3");
        for (i = 0; i < float_literal_count; i++) {
            emit("%s:", float_label(i));
            emit("    .double %.17g", float_literals[i]);
        }
    }

    if (!target_is_macos) {
        emit("");
        emit("    .section .note.GNU-stack,\"\",@progbits");
    }
}

/* ================================================================
 * DRIVER
 * ================================================================ */

typedef enum {
    TARGET_X86_64,
    TARGET_ARM64
} Target;

/*
 * Read the whole file into a NUL-terminated buffer. The lexer needs the
 * final '\0' to recognise end of input.
 */
static char *read_file(const char *path) {
    FILE *file = fopen(path, "rb");
    long length;
    char *buffer;

    if (!file) {
        perror(path);
        exit(1);
    }

    fseek(file, 0, SEEK_END);
    length = ftell(file);
    fseek(file, 0, SEEK_SET);

    if (length < 0) {
        fprintf(stderr, "drift: could not read '%s'\n", path);
        fclose(file);
        exit(1);
    }

    buffer = allocate((size_t)length + 1);
    if (fread(buffer, 1, (size_t)length, file) != (size_t)length) {
        fprintf(stderr, "drift: could not read '%s'\n", path);
        fclose(file);
        exit(1);
    }

    buffer[length] = '\0';
    fclose(file);
    return buffer;
}

static void print_usage(void) {
    fprintf(stderr,
            "Usage:  drift [-arch x86_64|arm64] [-macos] input.mc\n");
}

int main(int argc, char **argv) {
    const char *input_path = NULL;
    Target target = TARGET_X86_64;
    char *source_buffer;
    ASTNode *program;
    int i;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-arch") == 0 && i + 1 < argc) {
            i++;
            if (strcmp(argv[i], "x86_64") == 0) {
                target = TARGET_X86_64;
            } else if (strcmp(argv[i], "arm64") == 0) {
                target = TARGET_ARM64;
            } else {
                fprintf(stderr, "drift: unknown architecture '%s'\n",
                        argv[i]);
                return 1;
            }
        } else if (strcmp(argv[i], "-macos") == 0) {
            target_is_macos = 1;
        } else {
            input_path = argv[i];
        }
    }

    if (!input_path) {
        print_usage();
        return 1;
    }

    /*
     * The compiler pipeline:
     *   1. read the file
     *   2. lex + parse it into an AST
     *   3. walk the AST and emit assembly
     */
    source_buffer = read_file(input_path);
    source = source_buffer;
    source_position = 0;
    output = stdout;

    next_token();               /* load the first token */
    program = parse_program();
    program_root = program;     /* calls need to know function signatures */

    if (target == TARGET_X86_64) {
        generate_x86_program(program);
    } else {
        generate_arm_program(program);
    }

    free(source_buffer);
    return 0;
}
