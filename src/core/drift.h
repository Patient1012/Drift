#ifndef DRIFT_H
#define DRIFT_H

/*
 * drift.h - shared types, declarations, and forward declarations for the
 * Drift compiler.
 *
 * The compiler was previously a single monolithic file (drift.c). It has been
 * split into modules:
 *
 *   lexer.c      turns source text into tokens
 *   parser.c     turns tokens into an AST (including while/for loops)
 *   codegen.c    shared helpers: labels, locals, frame, type inference
 *   x86.c        x86-64 backend (including while/for codegen)
 *   arm.c        ARM64 backend (including while/for codegen)
 *   driver.c     file reading, CLI parsing, main()
 *
 * This header holds everything the modules need to share: token types, the
 * AST node type, the Type enum, global compiler state, and function
 * declarations that cross module boundaries.
 */

#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>

/* ================================================================
 * LIMITS
 * ================================================================ */

/* Upper bounds on program sizes. Raising these requires recompilation. */
#define MAX_NAME 64
#define MAX_FLOAT_LITERALS 128
#define MAX_MODULES 64
#define MAX_IMPORTS 16
#define MAX_RUNTIME_OBJECTS 16
#define STACK_ALIGNMENT 16

/* Initial capacities for dynamically grown arrays. */
#define INITIAL_FUNCTION_CAPACITY 16
#define INITIAL_PARAMETER_CAPACITY 8
#define INITIAL_ARGUMENT_CAPACITY 8
#define INITIAL_ARRAY_INIT_CAPACITY 8
#define INITIAL_STATEMENT_CAPACITY 16
#define INITIAL_LOCAL_CAPACITY 16
#define MAX_ARRAY_BYTES 65536

/* ================================================================
 * TOKENS
 * ================================================================ */

/*
 * DriftTokenType enumerates every token the lexer can produce.
 *
 * Type keywords (TOK_I8 ... TOK_STR) can start a declaration. Control-flow
 * keywords include TOK_IF, TOK_ELSE, TOK_WHILE, TOK_FOR (the two loop
 * keywords added for this feature), TOK_RETURN, and the boolean literals.
 */
typedef enum {
    /* types */
    TOK_I8,
    TOK_I16,
    TOK_I32,
	TOK_I64,
    TOK_UI8,
    TOK_UI16,
    TOK_UI32,
    TOK_F32,
    TOK_F64,
    TOK_STR,
    TOK_CHAR,

    /* qualifiers */
    TOK_CONST,

    /* compound types */
    TOK_STRUCT,
    TOK_ENUM,

    /* keywords */
    TOK_IF,
    TOK_ELSE,
    TOK_WHILE,   /* while (cond) { ... } */
    TOK_FOR,     /* for (init; cond; update) { ... } */
    TOK_BREAK,   /* break; - exit enclosing loop */
    TOK_CONTINUE,/* continue; - next iteration of enclosing loop */
    TOK_RETURN,
    TOK_VOID,    /* void return type */
    TOK_DEFER,   /* defer { ... } - deferred cleanup on scope exit */
    TOK_IMPORT,  /* import("module"); */
    TOK_BOOL,
    TOK_TRUE,
    TOK_FALSE,
    TOK_NULL,   /* null pointer literal */

    /* literals */
    TOK_IDENT,   /* ordinary identifier / variable name */
    TOK_NUM,     /* integer literal */
    TOK_FNUM,    /* 64-bit floating-point literal */
    TOK_FNUM32,  /* 32-bit floating-point literal (f/F suffix) */
    TOK_CHARLIT, /* character literal */
    TOK_STRING,  /* string literal "..." */

    /* arithmetic */
    TOK_PLUS,
    TOK_MINUS,
    TOK_STAR,
    TOK_SLASH,

    /* compound assignment */
    TOK_PLUS_ASSIGN,   /* += */
    TOK_MINUS_ASSIGN,  /* -= */
    TOK_STAR_ASSIGN,   /* *= */
    TOK_SLASH_ASSIGN,  /* /= */

    /* comparison */
    TOK_LT,
    TOK_GT,
    TOK_EQ,
    TOK_NEQ,

    /* punctuation */
    TOK_ASSIGN,
    TOK_DOT,     /* . namespace access: maths.sqrt */
    TOK_LPAREN,
    TOK_RPAREN,
    TOK_LBRACE,
    TOK_RBRACE,
    TOK_SEMI,
    TOK_COMMA,
    TOK_AMP,     /* & address-of */
    TOK_OR,      /* | */
    TOK_XOR,     /* ^ */
    TOK_TILDE,   /* ~ */
    TOK_QUESTION,/* ? */
    TOK_COLON,   /* : */
    TOK_BANG,    /* ! heap allocation marker (type suffix) */
    TOK_LBRACKET,/* [ array length / index */
    TOK_RBRACKET,/* ] */

    TOK_EOF
} DriftTokenType;

/*
 * A token is the smallest meaningful piece of source text. `name` holds the
 * source spelling (useful in error messages); `value` / `double_value` hold
 * the decoded literal; `line` is the source line for diagnostics.
 */
typedef struct {
    DriftTokenType type;
    char *name;          /* dynamically allocated spelling */
    int value;
    double double_value;
    int line;
} Token;

/* Return a human-readable spelling of a token type (for error messages). */
extern const char *token_type_name(DriftTokenType type);

/*
 * Require the current token to be of a given type, then advance. Defined in
 * lexer.c.
 */
extern void expect(DriftTokenType type);

/* Save / restore lexer state (used for one-token lookahead in the parser). */
typedef struct {
    int position;
    int line;
    Token token;
} LexerState;

extern LexerState save_lexer(void);
extern void restore_lexer(LexerState state);

/* ================================================================
 * TYPES
 * ================================================================ */

/*
 * The types Drift can store and pass around. i16 and char are signed: they
 * are sign-extended when loaded and truncated when stored, while arithmetic
 * is performed at 32 bits. f32 is IEEE binary32 in a 4-byte slot and f64 is
 * IEEE binary64 in an 8-byte slot.
 */
struct ASTNode;

typedef enum {
    TYPE_VOID,
    TYPE_I8,
    TYPE_I16,
    TYPE_I32,
    TYPE_I64,
    TYPE_UI8,
    TYPE_UI16,
    TYPE_UI32,
    TYPE_CHAR,
    TYPE_BOOL,
    TYPE_STR,
    TYPE_F32,
    TYPE_F64,
    TYPE_STRUCT,
    TYPE_ENUM,
} Type;

typedef struct {
    Type base;
    int pointer_depth;
    int is_heap;
    int is_nullable; /* 1 when this type may hold NULL (written T?) */
    int struct_index; /* index into struct_defs when base == TYPE_STRUCT */
    int enum_index;   /* index into enum_defs when base == TYPE_ENUM */
    int array_length; /* 0 for scalars, >0 for T[N] arrays of the described element type */
} TypeSpec;

#define MAX_STRUCTS 32
#define MAX_STRUCT_FIELDS 16
#define MAX_ENUMS 32
#define MAX_ENUMERATORS 64
#define MAX_ENUM_CONSTANTS 256

/* A single field within a struct definition. */
typedef struct {
    char name[MAX_NAME];
    Type type;
    int pointer_depth;
    int is_heap;
    int is_nullable; /* 1 when this field may hold NULL */
    int offset;   /* byte offset from the start of the struct */
    int size;     /* byte size of the field */
} StructField;

/* A compiled struct definition. */
typedef struct {
    char name[MAX_NAME];
    StructField fields[MAX_STRUCT_FIELDS];
    int field_count;
    int total_size;
} StructDef;

/* Global struct definition table. */
extern StructDef struct_defs[MAX_STRUCTS];
extern int struct_def_count;

/* Look up a struct definition by name. Returns index, or -1 if not found. */
extern int find_struct_def(const char *name);

/* Register a struct definition. Returns its index. */
extern int add_struct_def(const char *name);

/* A single named enumerator within an enum definition. */
typedef struct {
    char name[MAX_NAME];
    int value;
} EnumConstant;

/* A compiled enum definition. Enumerator values are C-style int constants. */
typedef struct {
    char name[MAX_NAME];
    EnumConstant constants[MAX_ENUMERATORS];
    int constant_count;
} EnumDef;

/* Global enum definition table and flat enumerator constant table. */
extern EnumDef enum_defs[MAX_ENUMS];
extern int enum_def_count;
extern EnumConstant enum_constants[MAX_ENUM_CONSTANTS];
extern int enum_constant_count;

/* Look up an enum definition by tag name. Returns index, or -1 if not found. */
extern int find_enum_def(const char *name);

/* Register an enum definition. Returns its index. */
extern int add_enum_def(const char *name);

/* Register an enumerator constant. Errors on a duplicate name. */
extern int add_enum_constant(const char *name, int value, int enum_index);

/* Look up an enumerator constant by name. Returns 1 and sets *value_out,
 * or returns 0 if the name is not an enumerator. */
extern int find_enum_constant(const char *name, int *value_out);

extern int is_float_type(Type type);
extern int is_pointer_like(int pointer_depth, int is_heap);
extern int type_size(Type type);
extern int type_desc_size(Type type, int pointer_depth);
extern int type_element_size(Type type, int pointer_depth, int struct_index);
extern const char *type_name(Type type);
extern int eval_int_const_expr(struct ASTNode *node, int *value_out);


/*
 * Read a type keyword from the current token and advance past it. Defined in
 * parser.c.
 */
extern Type parse_type(void);
extern TypeSpec parse_type_spec(void);

/*
 * Return true when the token is one of the type keywords that can start a
 * declaration. Used by the for-loop parser to decide whether the initializer
 * is typed (`for (i32 i = 0; ...)`) or untyped (`for (i = 0; ...)`).
 */
extern int is_type_token(DriftTokenType type);

/* ================================================================
 * ABSTRACT SYNTAX TREE
 * ================================================================ */

/*
 * Every node has exactly one NodeType, which tells the rest of the compiler
 * which member of the union below is valid.
 */
typedef enum {
    NODE_PROGRAM,               /* the whole file: functions and imports */
    NODE_FUNCTION,              /* i32 name(params) { body } */
    NODE_BLOCK,                 /* { statements... } */
    NODE_RETURN,                /* return expression; */
    NODE_IF,                    /* if (condition) { ... } else { ... } */
    NODE_WHILE,                 /* while (condition) { ... }   (new) */
    NODE_FOR,                   /* for (init; cond; update) { ... } (new) */
    NODE_BREAK,                 /* break; - exit enclosing loop */
    NODE_CONTINUE,              /* continue; - next iteration of enclosing loop */
    NODE_DEFER,                 /* defer { ... } - cleanup on scope exit (new) */
    NODE_IMPORT,                /* import("module", ...); */
    NODE_NAMESPACE_ACCESS,      /* namespace.identifier */
    NODE_VAR_DECL,              /* i32 name = expression; */
    NODE_ASSIGN,                /* name = expression; */
    NODE_BINARY,                /* left op right */
    NODE_CALL,                  /* name(arguments...) */
    NODE_NUMBER,                /* an integer or character literal */
    NODE_NULL,                  /* null pointer literal */
    NODE_FNUMBER,               /* a floating-point literal */
    NODE_STRING,                /* a string literal */
    NODE_IDENTIFIER,            /* a variable name */
    NODE_EXPRESSION_STATEMENT,  /* expression; */
    NODE_ADDR,                  /* &name (address-of) */
    NODE_DEREF,                 /* *expr (pointer dereference) */
    NODE_DEREF_ASSIGN,          /* *expr = expr; */
    NODE_STRUCT_DECL,           /* struct Name { ... }; (top-level declaration) */
    NODE_STRUCT_ACCESS,         /* expr.field */
    NODE_STRUCT_TYPE,           /* struct Name used as a type */
    NODE_ENUM_DECL,             /* enum Name { ... }; (top-level declaration) */
    NODE_ARRAY_INIT,            /* { expr, expr, ... } array initializer */
    NODE_INDEX,                 /* array[index] expression */
    NODE_INDEX_ASSIGN,          /* array[index] = expr; (or compound assignment) */
} NodeType;

struct ASTNode;

/*
 * Forward declaration so the union can reference ASTNode pointers.
 */
struct ASTNode {
    NodeType type;
    int line;                   /* source line, used in error messages */

    union {
        /* NODE_PROGRAM */
        struct {
            struct ASTNode **functions;
            struct ASTNode **imports;
            int function_count;
            int import_count;
            int function_capacity;
            int import_capacity;
        } program;

        /* NODE_FUNCTION */
        struct {
            char name[MAX_NAME];
            char **parameters;        /* dynamically allocated array of char* */
            Type *parameter_types;    /* dynamically allocated array */
            int *parameter_pointer_depths;
            int *parameter_is_heap;
            int *parameter_is_nullable;
            int parameter_count;
            int parameter_capacity;
            Type return_type;
            int return_pointer_depth;
            int return_is_heap;
            int return_is_nullable;
            struct ASTNode *body;
        } function;

        /* NODE_BLOCK */
        struct {
            struct ASTNode **statements;
            int count;
            int capacity;
        } block;

        /* NODE_RETURN */
        struct {
            struct ASTNode *expression;
        } return_statement;

        /* NODE_IF */
        struct {
            struct ASTNode *condition;
            struct ASTNode *then_body;
            struct ASTNode *else_body;
        } if_statement;

        /* NODE_WHILE
         * `condition` is evaluated before each iteration; `body` is a
         * NODE_BLOCK that runs while the condition is true.
         */
        struct {
            struct ASTNode *condition;
            struct ASTNode *body;
        } while_statement;

        /* NODE_FOR
         * `initializer` is a NODE_VAR_DECL declaring the loop counter. The
         * type is optional: `for (i = 0; ...)` defaults to i32, while
         * `for (i32 i = 0; ...)` uses the written type.
         * `condition` and `update` are expressions; `body` is a NODE_BLOCK.
         */
        struct {
            struct ASTNode *initializer;
            struct ASTNode *condition;
            struct ASTNode *update;
            struct ASTNode *body;
        } for_statement;

        /* NODE_DEFER
         * `defer { ... }` - the body block runs when the enclosing scope
         * exits (when the function returns or falls through). Multiple
         * defers run in LIFO order (last deferred, first executed).
         */
        struct {
            struct ASTNode *body;
        } defer_statement;

        /* NODE_VAR_DECL */
        struct {
            char name[MAX_NAME];
            Type type;
            int pointer_depth;
            int is_heap; /* owning heap allocation via ! */
            int is_nullable; /* 1 when this variable may hold NULL */
            int is_const; /* compile-time constant: cannot be reassigned */
            int struct_index; /* index into struct_defs when type == TYPE_STRUCT */
            int enum_index;   /* index into enum_defs when type == TYPE_ENUM */
            int array_length; /* 0 for scalars, >0 for fixed-size stack arrays */
            struct ASTNode *initializer;
        } var_decl;

        /* NODE_ASSIGN */
        struct {
            DriftTokenType op;       /* TOK_ASSIGN (=) or a compound assignment op */
            char name[MAX_NAME];
            char field[MAX_NAME];    /* field name for struct.field = expr */
            int has_field;           /* 1 if this is a struct field assignment */
            struct ASTNode *expression;
        } assign;

        /* NODE_BINARY */
        struct {
            DriftTokenType op;
            struct ASTNode *left;
            struct ASTNode *right;
        } binary;

        /* NODE_CALL */
        struct {
            char name[MAX_NAME];
            struct ASTNode **arguments;
            int argument_count;
            int argument_capacity;
        } call;

        /* NODE_IMPORT
         * import("module1", "module2");
         * `names` holds the module name strings, `count` how many. */
        struct {
            char names[MAX_IMPORTS][MAX_NAME];
            int count;
        } import_statement;

        /* NODE_NAMESPACE_ACCESS
         * namespace.identifier, e.g. maths.sqrt. */
        struct {
            char namespace[MAX_NAME];
            char name[MAX_NAME];
        } namespace_access;

        /* NODE_NUMBER */
        struct {
            int value;
        } number;

        /* NODE_FNUMBER
         * `is_f32` is set for literals written with an f/F suffix. The value
         * is always decoded as a double first; the literal is rounded to
         * binary32 when the backends emit it.
         */
        struct {
            double value;
            int is_f32;
        } float_number;

        /* NODE_STRING
         * `index` refers to an entry in the string literal pool
         * (see codegen.c). The label for the pooled string is produced by
         * string_label(index).
         */
        struct {
            int index;
        } string;

        /* NODE_IDENTIFIER */
        struct {
            char name[MAX_NAME];
        } identifier;

        /* NODE_EXPRESSION_STATEMENT */
        struct {
            struct ASTNode *expression;
        } expression_statement;

        /* NODE_ADDR / NODE_DEREF */
        struct {
            struct ASTNode *operand;
        } unary;

        /* NODE_DEREF_ASSIGN: *target = expression; */
        struct {
            struct ASTNode *target;
            struct ASTNode *expression;
        } deref_assign;

        /* NODE_STRUCT_DECL: struct Name { ... }; */
        struct {
            char name[MAX_NAME];
            StructField fields[MAX_STRUCT_FIELDS];
            int field_count;
            int total_size;
        } struct_decl;

        /* NODE_STRUCT_ACCESS: expr.field */
        struct {
            struct ASTNode *object;
            char field[MAX_NAME];
            int field_index;   /* index of field within the struct */
            int field_offset;  /* byte offset from struct base */
        } struct_access;

        /* NODE_STRUCT_TYPE: struct Name as a type specifier */
        struct {
            char name[MAX_NAME];
            int struct_index;  /* index into struct_defs */
        } struct_type;

        /* NODE_ENUM_DECL: enum Name { A, B = 2, ... }; */
        struct {
            char name[MAX_NAME];
            int enum_index;    /* index into enum_defs */
        } enum_decl;

        /* NODE_ARRAY_INIT: { expr, expr, ... } */
        struct {
            struct ASTNode **elements;
            int count;
            int capacity;
        } array_init;

        /* NODE_INDEX: base[index] */
        struct {
            struct ASTNode *base;
            struct ASTNode *index;
        } index;

        /* NODE_INDEX_ASSIGN: name[index] op= expression; */
        struct {
            char name[MAX_NAME];
            struct ASTNode *index;
            DriftTokenType op;
            struct ASTNode *expression;
        } index_assign;
    };
};

/* Create an empty node of the given type (defined in parser.c). */
extern struct ASTNode *new_node(NodeType type);

/* ================================================================
 * GLOBAL COMPILER STATE
 * ================================================================ */

/* The whole source file is read into memory once. */
extern const char *source;
extern int source_position;
extern int current_line;

/* The token the parser is currently looking at. */
extern Token token;

/* Used to make unique .L0, .L1, ... labels. */
extern int next_label_id;

/* ================================================================
 * TARGET AND PLATFORM MODEL
 * ================================================================ */

/*
 * The instruction-set architecture the compiler emits code for. This is a
 * code-generation concern and is deliberately separate from the host
 * operating system and the object-file format.
 */
typedef enum {
    TARGET_X86_64,
    TARGET_ARM64,
    TARGET_UNKNOWN
} Target;

/* Operating systems Drift knows how to target. */
typedef enum {
    DRIFT_OS_LINUX,
    DRIFT_OS_MACOS,
    DRIFT_OS_WINDOWS,
    DRIFT_OS_UNKNOWN
} DriftOS;

/* Object formats Drift knows how to produce through the system toolchain. */
typedef enum {
    DRIFT_FORMAT_ELF,
    DRIFT_FORMAT_MACHO,
    DRIFT_FORMAT_COFF,
    DRIFT_FORMAT_UNKNOWN
} DriftObjectFormat;

/* The tool used to assemble or link. */
typedef enum {
    TOOL_KIND_GNU_AS,      /* GNU as (ELF) */
    TOOL_KIND_DRIVER,      /* clang/cc/gcc compiler driver */
    TOOL_KIND_UNKNOWN
} ToolKind;

/* Target state shared with the code generators. */
extern DriftOS target_os;
extern Target target_arch;
extern DriftObjectFormat target_object_format;
extern int target_is_macos;
extern int target_is_windows;
extern int target_is_elf;

/* Where generated assembly is written (stdout by default). */
extern FILE *output;

/* Source path used in diagnostics (may be NULL). */
extern const char *source_path;

/* Optional cleanup hook run when a fatal compiler error exits. */
extern void (*fatal_cleanup)(void);

/* The whole parsed program, used to look up function signatures at calls. */
extern struct ASTNode *program_root;

/* Emit the read-only data section directive for the selected object format. */
extern void emit_readonly_data_section(void);

/* Emit directives that should only appear in ELF output. */
extern void emit_elf_notes(void);

/* One local variable in the current function. */
typedef struct Local {
    char name[MAX_NAME];
    Type type;
    int pointer_depth; /* 0 = scalar, 1 = T*, 2 = T** ... */
    int is_heap;       /* 1 if declared with ! (owning heap allocation) */
    int struct_index;  /* index into struct_defs when type == TYPE_STRUCT */
    int array_length;  /* 0 for scalars, >0 for fixed-size stack arrays */
    int element_size;  /* byte stride of one array element (valid when array_length > 0) */
    int offset;
} Local;

extern Local *locals;           /* dynamically allocated array */
extern int local_count;         /* how many locals are currently registered */
extern int local_capacity;      /* current capacity of the locals array */
extern int frame_size;          /* bytes needed for locals, before alignment */

/* Floating-point literals are pooled and emitted into the data section. */
typedef struct {
    double value;
    int is_f32;
} FloatLiteral;

extern FloatLiteral float_literals[MAX_FLOAT_LITERALS];
extern int float_literal_count;

/* String literals are pooled and emitted into the read-only data section.
 * Each string is heap-allocated so there is no fixed maximum length. */
typedef struct {
    char *value;
} StringLiteral;

extern StringLiteral *string_literals;   /* dynamically grown pool */
extern int string_literal_count;
extern int string_literal_capacity;

/* Add a string literal to the pool, returning its index. */
extern int add_string_literal(const char *value);

/* Return a label name (.Lstr0, .Lstr1, ...) for a pooled string. */
extern const char *string_label(int index);

/* ================================================================
 * ERRORS AND MEMORY
 * ================================================================ */

/* Report a fatal error at the current line and exit. */
extern void error(const char *format, ...);

/* Report a fatal error at a specific source line and exit. */
extern void error_at(int line, const char *format, ...);

/* Allocate zeroed memory, exiting on failure. */
extern void *allocate(size_t size);

/* Add a float literal to the pool, returning its index. */
extern int add_float_literal(double value, int is_f32);

/* Return a label name (.Lfloat0, .Lfloat1, ...) for a pooled float. */
extern const char *float_label(int index);

/* ================================================================
 * LEXER
 * ================================================================ */

/* Skip whitespace and comments, counting newlines for diagnostics. */
extern void skip_whitespace(void);

/* Read the next token from source into the global `token`. */
extern void next_token(void);

/* ================================================================
 * SEMANTIC / OWNERSHIP ANALYSIS
 * ================================================================ */

extern void analyze_program(struct ASTNode *program);

/* ================================================================
 * PARSER
 * ================================================================ */

/* Parse the whole program (a list of functions until EOF). */
extern struct ASTNode *parse_program(void);

/* ================================================================
 * SHARED CODE-GENERATION HELPERS
 * ================================================================ */

/* Print one line of assembly to `output`. */
extern void emit(const char *format, ...);

/* Produce a unique label id (.L0, .L1, ...). */
extern int new_label(void);

/* macOS expects an underscore in front of C symbol names. */
extern const char *platform_symbol(const char *name);

/* Look up a variable name in the current function's symbol table. */
extern Local *find_local(const char *name);

/*
 * Give a local variable the next stack slot and return its entry.
 * i32/i16 and char each use a 4-byte slot; f64 uses an 8-byte slot.
 */
extern Local *add_local(const char *name, Type type);
extern Local *add_local_desc(const char *name, Type type, int pointer_depth, int is_heap,
                             int struct_index, int array_length);
extern struct Local *resolve_array_index(const char *name, struct ASTNode *index,
                                         int line, int *const_index_out);

/* Find a function declaration so its signature can be used at call sites. */
extern struct ASTNode *find_function(const char *name);

/*
 * Signatures exported by imported modules (std.io, etc.). These are loaded
 * from prototype declarations in the resolved module files before codegen.
 */
#define MAX_IMPORTED_FUNCTIONS 128
#define MAX_IMPORTED_PARAMS 8

typedef struct {
    char name[MAX_NAME * 2];       /* qualified name, e.g. "io.println" */
    char module[MAX_NAME];         /* module name, e.g. "std.io" */
    char component[MAX_NAME];      /* runtime component, or "" for user modules */
    Type return_type;
    Type parameter_types[MAX_IMPORTED_PARAMS];
    int parameter_count;
} ImportedFunction;

extern ImportedFunction imported_functions[MAX_IMPORTED_FUNCTIONS];
extern int imported_function_count;

/* Look up an imported function by its qualified name. Returns NULL if absent. */
extern ImportedFunction *find_imported_function(const char *name);

/* Resolved signature of a function defined locally or imported. */
typedef struct {
    Type return_type;
    Type parameter_types[MAX_IMPORTED_PARAMS];
    int parameter_count;
    int return_is_heap;
    int return_pointer_depth;
} FunctionSignature;

/* Fill `out` from an imported module or a local function. Returns 1 if found. */
extern int find_function_signature(const char *name, FunctionSignature *out);

/* Return true when the token is a comparison operator. */
extern int is_comparison_op(DriftTokenType op);

/* Work out whether an expression produces a floating-point value. */
extern Type infer_type(struct ASTNode *node);

/* A binary operation uses doubles when either operand is a double. */
extern Type binary_operand_type(struct ASTNode *node);

/* The declared type of the n-th argument of a call, or i32 if unknown. */
extern Type call_argument_type(struct ASTNode *call, int index);

/*
 * Walk a function body and register every local variable before codegen.
 * Handles blocks, if/else, while, and for bodies.
 */
extern void scan_locals(struct ASTNode *node);

/* Deferred cleanup blocks. */
#define MAX_DEFERS 64
extern void defer_add(struct ASTNode *body);
extern int defer_count_get(void);
extern struct ASTNode *defer_get(int index);
extern void defer_clear(void);

/*
 * Work out how much stack space a function needs. Scans the body once to
 * reserve space for every local, then resets so codegen rebuilds in order.
 */
extern int prepare_frame(struct ASTNode *function);

/* Free the per-function locals array after code generation. */
extern void free_locals(void);

/* Mangle a qualified name for use as a symbol: replace '.' with '_'. */
extern int mangle_symbol(const char *input, char *output, size_t output_size);

/* ================================================================
 * x86-64 CODE GENERATOR
 * ================================================================ */

/* Emit a complete x86-64 program (called from driver.c). */
extern void generate_x86_program(struct ASTNode *program);

/* ================================================================
 * ARM64 CODE GENERATOR
 * ================================================================ */

/* Emit a complete ARM64 program (called from driver.c). */
extern void generate_arm_program(struct ASTNode *program);

/* ================================================================
 * PLATFORM AND PROCESS EXECUTION
 * ================================================================ */

#define DRIFT_MAX_PATH 1024
#define DRIFT_MAX_MESSAGE 4096
#define DRIFT_MAX_PROBLEMS 8

/* Result of running an external process with captured output. */
typedef struct {
    char *data;          /* combined stdout/stderr, NUL-terminated */
    size_t length;
    int exit_code;
    int started;
} ProcessResult;

DriftOS platform_host_os(void);
Target platform_host_arch(void);
const char *platform_os_name(DriftOS os);
const char *platform_arch_name(Target arch);
const char *platform_exe_suffix(DriftOS os);
const char *platform_object_suffix(DriftObjectFormat format);
const char *platform_path_separator(void);
int platform_is_executable(const char *path);
int platform_find_executable(const char *name, char *out, size_t out_size);
int platform_run_capture(const char *const argv[], ProcessResult *result);
int platform_run_inherit(const char *const argv[], int *exit_code,
                         char *error, size_t error_size);
void platform_free_process(ProcessResult *result);
int platform_file_exists(const char *path);
/* Modification time in nanoseconds, or -1 when the file cannot be stat'd. */
int64_t platform_file_mtime(const char *path);
int platform_mkdir_p(const char *path);
int platform_remove_tree(const char *path);
int platform_path_join(char *out, size_t out_size,
                       const char *directory, const char *name);
void platform_path_dirname(const char *path, char *out, size_t out_size);
void platform_path_stem(const char *path, char *out, size_t out_size);
const char *platform_path_basename(const char *path);
int platform_path_is_absolute(const char *path);
int platform_make_temp_dir(char *out, size_t out_size, const char *prefix);

/* Shared path helper (path_utils.c): copy a directory with trailing separator. */
int path_normalise_directory(char *out, size_t out_size, const char *directory);

/* ================================================================
 * TOOLCHAIN AND CONFIGURATION
 * ================================================================ */

#define DRIFT_VERSION "0.3.0"
#define DRIFT_CONFIG_FILE "drift.toml"

typedef struct {
    DriftOS target_os;
    Target target_arch;
    char assembler[DRIFT_MAX_PATH];
    char linker[DRIFT_MAX_PATH];
    char build_dir[DRIFT_MAX_PATH];
    char output_name[DRIFT_MAX_PATH];
    int keep_intermediates;
    int debug;
    int has_target_os;
    int has_target_arch;
    int has_assembler;
    int has_linker;
    int has_build_dir;
    int has_output_name;
    int has_keep_intermediates;
    int has_debug;
} DriftConfig;

typedef struct {
    DriftOS host_os;
    Target host_arch;
    DriftOS target_os;
    Target target_arch;
    DriftObjectFormat object_format;
    ToolKind assembler_kind;
    ToolKind linker_kind;
    char assembler[DRIFT_MAX_PATH];        /* configured name or path */
    char linker[DRIFT_MAX_PATH];
    char assembler_path[DRIFT_MAX_PATH];   /* resolved executable */
    char linker_path[DRIFT_MAX_PATH];
    char assembler_version[256];
    char linker_version[256];
    int assembler_found;
    int linker_found;
    int cross_compiling;
    int debug;
} Toolchain;

void config_init(DriftConfig *config);
int config_load(DriftConfig *config, const char *path,
                char *error, size_t error_size);
int config_apply_environment(DriftConfig *config,
                             char *error, size_t error_size);
int config_parse_os(const char *name, DriftOS *os);
int config_parse_arch(const char *name, Target *arch);
int config_parse_bool(const char *text, int *value);
int toolchain_resolve(Toolchain *toolchain, const DriftConfig *config,
                      char *error, size_t error_size);
void toolchain_print_selection(const Toolchain *toolchain, FILE *stream);
void toolchain_print_report(const Toolchain *toolchain,
                            const DriftConfig *config,
                            const char *config_path,
                            char problems[][256], int problem_count,
                            FILE *stream);
int toolchain_assemble(const Toolchain *toolchain,
                       const char *assembly_path, const char *object_path,
                       ProcessResult *result,
                       char *error, size_t error_size);
int toolchain_link(const Toolchain *toolchain,
                   const char *const object_paths[], int object_count,
                   const char *executable_path,
                   ProcessResult *result,
                   char *error, size_t error_size);
const char *toolchain_target_triple(const Toolchain *toolchain);

/* ================================================================
 * DRIVER
 * ================================================================ */

/* Read the whole file into a NUL-terminated buffer. */
extern char *read_file(const char *path);

/* Print usage to stderr. */
extern void print_usage(void);

/* ================================================================
 * MODULE RESOLUTION
 * ================================================================ */

/* Kind of module: std. prefixed standard library or a user module. */
typedef enum {
    MODULE_STD,   /* std. prefixed: resolved against stdlib directory */
    MODULE_USER   /* plain name: resolved relative to the source file */
} ModuleKind;

/* A resolved module. */
typedef struct {
    char name[MAX_NAME];     /* original module name, e.g. "std.maths" or "maths" */
    char resolved_path[DRIFT_MAX_PATH];
    ModuleKind kind;
    int resolved;            /* 1 when the module has been located */
} Module;

/* The set of modules imported during the current compilation. */
extern Module imported_modules[MAX_MODULES];
extern int imported_module_count;

/* Standard library directory. Centralised location discovery. */
extern char stdlib_directory[DRIFT_MAX_PATH];
extern int stdlib_directory_set;

/* Register an import statement's modules. Returns 0 on success, -1 on error. */
int module_register_import(const char *names[], int count);

/* Resolve a module name to a filesystem path. Returns 0 on success. */
int module_resolve(const char *module_name, char *out_path, size_t out_size);

/* Return 1 when the module has already been imported (duplicate check). */
int module_is_imported(const char *name);

/* Initialise the standard library directory from the environment or compiler path. */
void module_init_stdlib_directory(const char *compiler_path);

/* Parse and register interfaces exported by all resolved imported modules. */
int module_load_interfaces(void);

#endif /* DRIFT_H */
