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

/* ================================================================
 * GLOBAL STATE (definitions, declarations are in drift.h)
 * ================================================================ */

const char *source;            /* whole source file, NUL-terminated */
int source_position;           /* lexer's current character index */
int current_line = 1;          /* current source line (for error messages) */
Token token;                   /* the token the parser is looking at now */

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
                snprintf(token.name, MAX_NAME, "%gf", token.double_value);
            } else {
                token.type = TOK_FNUM;
                token.double_value = value;
                source_position = (int)(after - source);
                snprintf(token.name, MAX_NAME, "%g", token.double_value);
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
        } else if (strcmp(token.name, "while") == 0) {
            /* while keyword - added for while loops */
            token.type = TOK_WHILE;
        } else if (strcmp(token.name, "for") == 0) {
            /* for keyword - added for for loops */
            token.type = TOK_FOR;
        } else if (strcmp(token.name, "return") == 0) {
            token.type = TOK_RETURN;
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

/* Return a human-readable spelling of a token type (for error messages). */
const char *token_type_name(DriftTokenType type) {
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
    case TOK_FNUM32: return "32-bit floating-point number";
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
    return state;
}

void restore_lexer(LexerState state) {
    source_position = state.position;
    current_line = state.line;
    token = state.token;
}
