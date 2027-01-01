/*
 * lexer.c - turns Drift source text into tokens.
 *
 * The lexer reads the whole source buffer (held in the global `source`) and
 * produces one token at a time in the global `token`. The parser only ever
 * looks at `token` and calls next_token() to advance.
 *
 * Part of the Drift compiler, split out of the original monolithic drift.c.
 * See drift.h for the shared declarations.
 */

#include "drift.h"
#include <ctype.h>
#include <string.h>
#include <stdlib.h>

/* ================================================================
 * GLOBAL STATE (definitions, declarations are in drift.h)
 * ================================================================ */

const char *source;            /* whole source file, NUL-terminated */
int source_position;           /* lexer's current character index */
int current_line = 1;          /* current source line (for error messages) */
Token token;                   /* the token the parser is looking at now */

static char *dup_slice(const char *s, size_t n) {
    char *p = (char *)malloc(n + 1);
    if (!p) {
        error("out of memory");
    }
    memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

static char *dup_cstr(const char *s) {
    return dup_slice(s, strlen(s));
}

/* Replace token.name with a copy of [s, s+n). */
static void set_token_name_n(const char *s, size_t n) {
    char *new_name = dup_slice(s, n);
    free(token.name);
    token.name = new_name;
}

/* Replace token.name with a dynamically allocated copy of s. */
static void set_token_name(const char *s) {
    set_token_name_n(s, strlen(s));
}

/* Take ownership of an already-allocated NUL-terminated string. */
static void set_token_name_owned(char *s) {
    free(token.name);
    token.name = s;
}

/* ================================================================
 * LEXER
 * ================================================================ */

/*
 * Move past spaces, tabs, newlines and // comments. Newlines are counted so
 * later error messages can point at the right line.
 */
void skip_whitespace(void) {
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

static int is_ident_start(char c) {
    return isalpha((unsigned char)c) || c == '_';
}

static int is_ident_char(char c) {
    return isalnum((unsigned char)c) || c == '_';
}

/*
 * Read the next token from the source and store it in the global `token`.
 * This is the only function that advances through the source text.
 */
void next_token(void) {
    skip_whitespace();
    token.line = current_line;

    if (source[source_position] == '\0') {
        token.type = TOK_EOF;
        set_token_name("EOF");
        return;
    }

    /*
     * Numeric literal. A '.' or an exponent makes it a floating-point
     * literal; otherwise it is built digit by digit as an integer.
     */
    if (isdigit((unsigned char)source[source_position]) ||
        (source[source_position] == '.' &&
         isdigit((unsigned char)source[source_position + 1]))) {
        int end = source_position;
        while (isdigit((unsigned char)source[end])) {
            end++;
        }

        if (source[end] == '.' || source[end] == 'e' || source[end] == 'E' ||
            source[end] == 'f' || source[end] == 'F') {
            char *after;
            double value = strtod(source + source_position, &after);

            /* An f/F suffix makes the literal binary32 instead of binary64. */
            if (*after == 'f' || *after == 'F') {
                float fvalue = strtof(source + source_position, &after);
                token.type = TOK_FNUM32;
                token.double_value = (double)fvalue;
                source_position = (int)(after - source);
                if (source[source_position] == 'f' || source[source_position] == 'F') {
                    source_position++;
                }
            } else {
                token.type = TOK_FNUM;
                token.double_value = value;
                source_position = (int)(after - source);
            }
            {
                char tmp[MAX_NAME];
                snprintf(tmp, sizeof(tmp), token.type == TOK_FNUM32 ? "%gf" : "%g",
                         token.double_value);
                set_token_name(tmp);
            }
            return;
        }

        token.type = TOK_NUM;
        token.value = 0;
        while (isdigit((unsigned char)source[source_position])) {
            token.value = token.value * 10 + (source[source_position] - '0');
            source_position++;
        }
        {
            char tmp[MAX_NAME];
            snprintf(tmp, sizeof(tmp), "%d", token.value);
            set_token_name(tmp);
        }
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
        {
            char tmp[MAX_NAME];
            snprintf(tmp, sizeof(tmp), "'%c'", value ? value : ' ');
            set_token_name(tmp);
        }
        return;
    }

    /* String literal: "..." with basic escape sequences. */
    if (source[source_position] == '"') {
        size_t cap = 32;
        size_t length = 0;
        char *buffer = (char *)malloc(cap);
        if (!buffer) {
            error("out of memory");
            return;
        }
        source_position++; /* skip opening quote */
        while (source[source_position] != '"' &&
               source[source_position] != '\0' &&
               source[source_position] != '\n') {
            char ch;
            if (source[source_position] == '\\') {
                source_position++;
                switch (source[source_position]) {
                case 'n':  ch = '\n'; break;
                case 't':  ch = '\t'; break;
                case 'r':  ch = '\r'; break;
                case '0':  ch = '\0'; break;
                case '\\': ch = '\\'; break;
                case '"':  ch = '"';  break;
                default:
                    free(buffer);
                    error("unknown escape sequence in string literal");
                    return;
                }
                source_position++;
            } else {
                ch = source[source_position++];
            }
            if (length + 1 >= cap) {
                char *grown = (char *)realloc(buffer, cap * 2);
                if (!grown) {
                    free(buffer);
                    error("out of memory");
                    return;
                }
                buffer = grown;
                cap *= 2;
            }
            buffer[length++] = ch;
        }
        if (source[source_position] != '"') {
            free(buffer);
            error("unterminated string literal");
            return;
        }
        source_position++; /* skip closing quote */
        buffer[length] = '\0';
        token.type = TOK_STRING;
        set_token_name_owned(buffer); /* transfer ownership, no extra copy */
        return;
    }

    /* Identifier or keyword. */
    if (is_ident_start(source[source_position])) {
        int start = source_position;
        while (is_ident_char(source[source_position])) {
            source_position++;
        }
        set_token_name_n(source + start, (size_t)(source_position - start));

        {
            static const struct {
                const char *name;
                DriftTokenType type;
            } keywords[] = {
                {"i8", TOK_I8}, {"i16", TOK_I16}, {"i32", TOK_I32}, {"i64", TOK_I64},
                {"ui8", TOK_UI8}, {"ui16", TOK_UI16}, {"ui32", TOK_UI32},
                {"f32", TOK_F32}, {"f64", TOK_F64},
                {"str", TOK_STR}, {"char", TOK_CHAR}, {"bool", TOK_BOOL},
                {"const", TOK_CONST}, {"struct", TOK_STRUCT},
                {"enum", TOK_ENUM},
                {"if", TOK_IF}, {"else", TOK_ELSE},
                {"while", TOK_WHILE}, {"for", TOK_FOR},
                {"break", TOK_BREAK}, {"continue", TOK_CONTINUE},
                {"defer", TOK_DEFER}, {"return", TOK_RETURN}, {"void", TOK_VOID},
                {"import", TOK_IMPORT}, {"true", TOK_TRUE}, {"false", TOK_FALSE},
                {"null", TOK_NULL},
            };
            size_t i;
            token.type = TOK_IDENT;
            for (i = 0; i < sizeof(keywords) / sizeof(keywords[0]); i++) {
                if (strcmp(token.name, keywords[i].name) == 0) {
                    token.type = keywords[i].type;
                    break;
                }
            }
        }
        return;
    }

    /* Two-character operators. */
    {
        static const struct {
            char first;
            char second;
            DriftTokenType type;
            const char *name;
        } ops2[] = {
            {'=', '=', TOK_EQ, "=="},
            {'!', '=', TOK_NEQ, "!="},
            {'+', '=', TOK_PLUS_ASSIGN, "+="},
            {'-', '=', TOK_MINUS_ASSIGN, "-="},
            {'*', '=', TOK_STAR_ASSIGN, "*="},
            {'/', '=', TOK_SLASH_ASSIGN, "/="},
        };
        size_t i;
        for (i = 0; i < sizeof(ops2) / sizeof(ops2[0]); i++) {
            if (source[source_position] == ops2[i].first &&
                source[source_position + 1] == ops2[i].second) {
                token.type = ops2[i].type;
                set_token_name(ops2[i].name);
                source_position += 2;
                return;
            }
        }
    }

    /* Single-character tokens. */
    {
        char c = source[source_position++];
        char tmp[2] = {c, '\0'};
        set_token_name(tmp);
        switch (c) {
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
        case '.': token.type = TOK_DOT;    return;
        case '&': token.type = TOK_AMP;    return;
        case '|': token.type = TOK_OR;     return;
        case '^': token.type = TOK_XOR;    return;
        case '~': token.type = TOK_TILDE;  return;
        case '?': token.type = TOK_QUESTION; return;
        case ':': token.type = TOK_COLON;  return;
        case '!': token.type = TOK_BANG;   return;
        case '[': token.type = TOK_LBRACKET; return;
        case ']': token.type = TOK_RBRACKET; return;
        default:
            error("unexpected character '%c'", c);
        }
    }
}

/* Return a human-readable spelling of a token type (for error messages). */
const char *token_type_name(DriftTokenType type) {
    switch (type) {
    case TOK_I8:     return "i8";
    case TOK_I16:    return "i16";
    case TOK_I32:    return "i32";
    case TOK_UI8:    return "ui8";
    case TOK_UI16:   return "ui16";
    case TOK_UI32:   return "ui32";
    case TOK_I64:    return "i64";
    case TOK_F32:    return "f32";
    case TOK_F64:    return "f64";
    case TOK_STR:    return "str";
    case TOK_CHAR:   return "char";
    case TOK_BOOL:   return "bool";
    case TOK_CONST:  return "const";
    case TOK_STRUCT: return "struct";
    case TOK_ENUM:   return "enum";
    case TOK_TRUE:   return "true";
    case TOK_FALSE:  return "false";
    case TOK_NULL:   return "null";
    case TOK_IF:     return "if";
    case TOK_ELSE:   return "else";
    case TOK_WHILE:  return "while";
    case TOK_FOR:    return "for";
    case TOK_BREAK:  return "break";
    case TOK_CONTINUE: return "continue";
    case TOK_DEFER:  return "defer";
    case TOK_RETURN: return "return";
    case TOK_VOID:   return "void";
    case TOK_IMPORT: return "import";
    case TOK_STRING: return "string literal";
    case TOK_DOT:    return ".";
    case TOK_IDENT:  return "identifier";
    case TOK_NUM:    return "number";
    case TOK_FNUM:   return "floating-point number";
    case TOK_FNUM32: return "32-bit floating-point number";
    case TOK_CHARLIT: return "character literal";
    case TOK_PLUS:         return "+";
    case TOK_MINUS:        return "-";
    case TOK_STAR:         return "*";
    case TOK_SLASH:        return "/";
    case TOK_PLUS_ASSIGN:  return "+=";
    case TOK_MINUS_ASSIGN: return "-=";
    case TOK_STAR_ASSIGN:  return "*=";
    case TOK_SLASH_ASSIGN: return "/=";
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
    case TOK_AMP:    return "&";
    case TOK_OR:     return "|";
    case TOK_XOR:    return "^";
    case TOK_TILDE:  return "~";
    case TOK_QUESTION: return "?";
    case TOK_COLON:  return ":";
    case TOK_BANG:   return "!";
    case TOK_LBRACKET: return "[";
    case TOK_RBRACKET: return "]";
    case TOK_EOF:    return "end of file";
    }
    return "unknown token";
}

/*
 * Require the current token to have a particular type, then advance.
 */
void expect(DriftTokenType type) {
    if (token.type != type) {
        error("expected '%s' but found '%s'",
              token_type_name(type), token.name);
    }
    next_token();
}

/*
 * Save / restore lexer state for one-token lookahead in the parser.
 */
static char *dup_name_or_null(const char *s) {
    return s ? dup_cstr(s) : NULL;
}

LexerState save_lexer(void) {
    LexerState state;
    state.position = source_position;
    state.line = current_line;
    state.token = token;
    state.token.name = dup_name_or_null(token.name);
    return state;
}

void restore_lexer(LexerState state) {
    source_position = state.position;
    current_line = state.line;
    free(token.name);
    token = state.token;
    token.name = dup_name_or_null(state.token.name);
    free(state.token.name);
    state.token.name = NULL;
}
