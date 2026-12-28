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

/*
 * Replace token.name with a dynamically allocated copy of s.
 * Frees any previously stored name first.
 */
static void set_token_name(const char *s) {
    size_t len = strlen(s) + 1;
    char *new_name = (char *)malloc(len);
    if (!new_name) {
        error("out of memory");
    }
    memcpy(new_name, s, len);
    free(token.name);
    token.name = new_name;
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
    if (isdigit((int8_t)source[source_position]) ||
        (source[source_position] == '.' &&
         isdigit((int8_t)source[source_position + 1]))) {
        int end = source_position;

        while (isdigit((int8_t)source[end])) {
            end++;
        }

        if (source[end] == '.' || source[end] == 'e' || source[end] == 'E' ||
            source[end] == 'f' || source[end] == 'F') {
            char *after;
            double value = strtod(source + source_position, &after);

            /* An f/F suffix makes the literal binary32 instead of binary64. */
            if (*after == 'f' || *after == 'F') {
                /*
                 * Reparse with strtof so the decimal value is rounded to
                 * binary32 once rather than to binary64 and then again to
                 * binary32.
                 */
                float fvalue = strtof(source + source_position, &after);
                token.type = TOK_FNUM32;
                token.double_value = (double)fvalue;
                source_position = (int)(after - source);
                if (source[source_position] == 'f' ||
                    source[source_position] == 'F') {
                    source_position++;
                }
                {
                    char tmp[MAX_NAME];
                    snprintf(tmp, sizeof(tmp), "%gf", token.double_value);
                    set_token_name(tmp);
                }
            } else {
                token.type = TOK_FNUM;
                token.double_value = value;
                source_position = (int)(after - source);
                {
                    char tmp[MAX_NAME];
                    snprintf(tmp, sizeof(tmp), "%g", token.double_value);
                    set_token_name(tmp);
                }
            }
            return;
        }

        token.type = TOK_NUM;
        token.value = 0;
        while (isdigit((int8_t)source[source_position])) {
            /* '7' - '0' is the integer 7. */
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

    /* String literal: "..." with basic escape sequences.
     * The buffer grows dynamically so strings have no fixed maximum length. */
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
                cap *= 2;
                char *grown = (char *)realloc(buffer, cap);
                if (!grown) {
                    free(buffer);
                    error("out of memory");
                    return;
                }
                buffer = grown;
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
        set_token_name(buffer);
        free(buffer);
        token.type = TOK_STRING;
        return;
    }

    /*
     * Identifier or keyword. Read the whole word first, then decide whether
     * it is a reserved word or an ordinary name.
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
        {
            char *new_name = (char *)malloc((size_t)length + 1);
            if (!new_name) {
                error("out of memory");
            }
            memcpy(new_name, source + start, length);
            new_name[length] = '\0';
            free(token.name);
            token.name = new_name;
        }

        if (strcmp(token.name, "i8") == 0) {
            token.type = TOK_I8;
        } else if (strcmp(token.name, "i16") == 0) {
            token.type = TOK_I16;
        } else if (strcmp(token.name, "i32") == 0) {
            token.type = TOK_I32;
        } else if (strcmp(token.name, "ui8") == 0) {
            token.type = TOK_UI8;
        } else if (strcmp(token.name, "ui16") == 0) {
            token.type = TOK_UI16;
        } else if (strcmp(token.name, "ui32") == 0) {
            token.type = TOK_UI32;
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
        } else if (strcmp(token.name, "const") == 0) {
            token.type = TOK_CONST;
        } else if (strcmp(token.name, "struct") == 0) {
            token.type = TOK_STRUCT;
        } else if (strcmp(token.name, "if") == 0) {
            token.type = TOK_IF;
        } else if (strcmp(token.name, "else") == 0) {
            token.type = TOK_ELSE;
        } else if (strcmp(token.name, "while") == 0) {
            /* while keyword - added for while loops */
            token.type = TOK_WHILE;
        } else if (strcmp(token.name, "for") == 0) {
            /* for keyword - added for for loops */
            token.type = TOK_FOR;
        } else if (strcmp(token.name, "break") == 0) {
            token.type = TOK_BREAK;
        } else if (strcmp(token.name, "continue") == 0) {
            token.type = TOK_CONTINUE;
        } else if (strcmp(token.name, "defer") == 0) {
            /* defer keyword - deferred cleanup on scope exit */
            token.type = TOK_DEFER;
        } else if (strcmp(token.name, "return") == 0) {
            token.type = TOK_RETURN;
        } else if (strcmp(token.name, "void") == 0) {
            token.type = TOK_VOID;
        } else if (strcmp(token.name, "import") == 0) {
            /* import keyword - added for module imports */
            token.type = TOK_IMPORT;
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
     * Two-character operators must be checked before single-character ones,
     * otherwise "==" would become "=" followed by "=".
     */
    if (source[source_position] == '=' &&
        source[source_position + 1] == '=') {
        token.type = TOK_EQ;
        set_token_name("==");
        source_position += 2;
        return;
    }

    if (source[source_position] == '!' &&
        source[source_position + 1] == '=') {
        token.type = TOK_NEQ;
        set_token_name("!=");
        source_position += 2;
        return;
    }

    /* Compound assignment operators: +=, -=, *=, /= */
    if (source[source_position] == '+' &&
        source[source_position + 1] == '=') {
        token.type = TOK_PLUS_ASSIGN;
        set_token_name("+=");
        source_position += 2;
        return;
    }

    if (source[source_position] == '-' &&
        source[source_position + 1] == '=') {
        token.type = TOK_MINUS_ASSIGN;
        set_token_name("-=");
        source_position += 2;
        return;
    }

    if (source[source_position] == '*' &&
        source[source_position + 1] == '=') {
        token.type = TOK_STAR_ASSIGN;
        set_token_name("*=");
        source_position += 2;
        return;
    }

    if (source[source_position] == '/' &&
        source[source_position + 1] == '=') {
        token.type = TOK_SLASH_ASSIGN;
        set_token_name("/=");
        source_position += 2;
        return;
    }

    /* Everything else is a single-character token such as + or ; */
    {
        char character = source[source_position++];
        char tmp[2];
        tmp[0] = character;
        tmp[1] = '\0';
        set_token_name(tmp);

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
        case '.': token.type = TOK_DOT;    return;
        case '&': token.type = TOK_AMP;    return;
        case '|': token.type = TOK_OR;     return;
        case '^': token.type = TOK_XOR;    return;
        case '~': token.type = TOK_TILDE;  return;
        case '?': token.type = TOK_QUESTION; return;
        case ':': token.type = TOK_COLON;  return;
        case '!': token.type = TOK_BANG;   return;
        default:
            error("unexpected character '%c'", character);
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
    case TOK_TRUE:   return "true";
    case TOK_FALSE:  return "false";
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
    case TOK_BANG:   return "!";
    case TOK_EOF:    return "end of file";
    }
    return "unknown token";
}

/*
 * Require the current token to have a particular type, then advance. This
 * keeps parser functions short: expect(TOK_SEMI) means "there must be a
 * semicolon here".
 */
void expect(DriftTokenType type) {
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
LexerState save_lexer(void) {
    LexerState state;
    state.position = source_position;
    state.line = current_line;
    state.token = token;
    state.token.name = NULL;
    if (token.name) {
        size_t n = strlen(token.name) + 1;
        state.token.name = (char *)malloc(n);
        if (state.token.name) {
            memcpy(state.token.name, token.name, n);
        }
    }
    return state;
}

void restore_lexer(LexerState state) {
    source_position = state.position;
    current_line = state.line;
    if (token.name) {
        free(token.name);
        token.name = NULL;
    }
    token = state.token;
    token.name = NULL;
    if (state.token.name) {
        size_t n = strlen(state.token.name) + 1;
        token.name = (char *)malloc(n);
        if (token.name) {
            memcpy(token.name, state.token.name, n);
        }
    }
    free(state.token.name);
    state.token.name = NULL;
}
