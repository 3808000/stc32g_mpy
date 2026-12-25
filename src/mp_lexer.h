/*
 * Internal lexer interface for the STC32G MicroPython-compatible parser.
 * Not part of the public runtime API.
 */
#ifndef MP_LEXER_H
#define MP_LEXER_H

#include <stdint.h>
#include "mpy.h"

enum {
    TK_EOF = 0,
    TK_NEWLINE,
    TK_INDENT,
    TK_DEDENT,

    TK_NAME,
    TK_INT,
    TK_FLOAT,
    TK_STR,

    /* keywords */
    TK_IF,
    TK_ELIF,
    TK_ELSE,
    TK_WHILE,
    TK_FOR,
    TK_IN,
    TK_BREAK,
    TK_CONTINUE,
    TK_PASS,
    TK_DEF,
    TK_RETURN,
    TK_GLOBAL,
    TK_IMPORT,
    TK_FROM,
    TK_AS,
    TK_TRUE,
    TK_FALSE,
    TK_NONE,
    TK_AND,
    TK_OR,
    TK_NOT,
    TK_IS,
    TK_TRY,
    TK_EXCEPT,
    TK_FINALLY,
    TK_RAISE,
    TK_ASSERT,
    TK_DEL,

    /* operators / delimiters */
    TK_PLUS,
    TK_MINUS,
    TK_STAR,
    TK_SLASH,
    TK_DSLASH,
    TK_PERCENT,
    TK_DSTAR,
    TK_EQ,
    TK_NE,
    TK_LT,
    TK_LE,
    TK_GT,
    TK_GE,
    TK_ASSIGN,
    TK_PLUSEQ,
    TK_MINUSEQ,
    TK_STAREQ,
    TK_SLASHEQ,
    TK_DSLASHEQ,
    TK_PERCENTEQ,
    TK_ANDEQ,
    TK_OREQ,
    TK_XOREQ,
    TK_SHLEQ,
    TK_SHREQ,
    TK_LPAREN,
    TK_RPAREN,
    TK_LBRACK,
    TK_RBRACK,
    TK_LBRACE,
    TK_RBRACE,
    TK_COMMA,
    TK_COLON,
    TK_DOT,
    TK_SEMI,
    TK_AMP,
    TK_PIPE,
    TK_CARET,
    TK_TILDE,
    TK_LSHIFT,
    TK_RSHIFT,

    /* appended tokens (must stay after operators: op_tab encodes values) */
    TK_BYTES,
    TK_WITH
};

typedef struct MpTok {
    uint8_t     kind;
    uint16_t    line;
    const char *text;   /* NAME: points into source; STR: static lexer buffer */
    uint16_t    len;
    int32_t     ival;
    float       fval;
} MpTok;

void mp_lex_init(const char *src);
void mp_lex_next(MpTok *t);

#endif /* MP_LEXER_H */
