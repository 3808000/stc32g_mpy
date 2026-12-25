/*
 * Lexer for the STC32G MicroPython-compatible language subset.
 *
 * Produces NEWLINE / INDENT / DEDENT tokens, handles implicit line continuation
 * inside (), [] and {}, backslash continuation, comments, numbers, strings and
 * all operators/keywords of the supported subset.
 */
#include "mp_lexer.h"

#define LEX_MAX_INDENT   32
#define LEX_STRBUF_SIZE  1025   /* 1 KiB decoded upload chunk plus NUL */

typedef struct {
    const char *p;
    uint16_t    line;
    uint16_t    indents[LEX_MAX_INDENT];
    uint8_t     nindent;
    uint8_t     at_bol;        /* indentation of next line not processed yet */
    uint8_t     paren;         /* ()/[]/{} nesting depth for implicit lines */
    uint8_t     pending_dedent;
    uint8_t     err;
} MpLex;

static MpLex lx;
static char lex_strbuf[LEX_STRBUF_SIZE];

static void lex_err(const char *msg)
{
    if (!mp_parse_error[0]) {
        uint16_t i = 0;
        while (msg[i] && i < 95) {
            mp_parse_error[i] = msg[i];
            i++;
        }
        mp_parse_error[i] = 0;
        mp_parse_errline = lx.line;
    }
    lx.err = 1;
}

static void lex_fail(MpTok *t, const char *msg, uint16_t line)
{
    lex_err(msg);
    t->kind = TK_EOF;
    t->line = line;
}

static int ch_alpha(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static int ch_digit(char c)
{
    return c >= '0' && c <= '9';
}

static int ch_alnum(char c)
{
    return ch_alpha(c) || ch_digit(c);
}

static int hex_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Keywords in TK_IF..TK_DEL enum order. */
static const char kwtab[] =
    "if\0" "elif\0" "else\0" "while\0" "for\0" "in\0" "break\0"
    "continue\0" "pass\0" "def\0" "return\0" "global\0" "import\0"
    "from\0" "as\0" "True\0" "False\0" "None\0" "and\0" "or\0"
    "not\0" "is\0" "try\0" "except\0" "finally\0" "raise\0"
    "assert\0" "del";

static uint8_t keyword_kind(const char *s, uint16_t len)
{
    const char *p = kwtab;
    uint8_t k = TK_IF;

    /* Appended keyword kept outside the TK_IF..TK_DEL token range so the
     * numeric operator token values used by op_tab stay unchanged. */
    if (len == 4u && s[0] == 'w' && s[1] == 'i' &&
        s[2] == 't' && s[3] == 'h') {
        return TK_WITH;
    }
    while (k <= TK_DEL) {
        uint16_t i = 0;
        while (p[i] && i < len && p[i] == s[i]) i++;
        if (i == len && !p[i]) return k;
        while (*p) p++;
        if (k == TK_DEL) break;
        p++;
        k++;
    }
    return TK_NAME;
}

/* Operator table: token byte, operator text, NUL; longest first per prefix.
 * Numeric token values mirror the TK_* enum in mp_lexer.h (octal escapes). */
static const char op_tab[] =
    "\062+=\0\044+\0\063-=\0\045-\0\052**\0\064*=\0\046*\0\066//=\0"
    "\050//\0\065/=\0\047/\0\067%=\0\051%\0\053==\0\061=\0\054!=\0"
    "\073<<=\0\113<<\0\056<=\0\055<\0\074>>=\0\114>>\0\060>=\0\057>\0"
    "\070&=\0\107&\0\071|=\0\110|\0\072^=\0\111^\0\112~\0\075(\0\076)\0"
    "\077[\0\100]\0\101{\0\102}\0\103,\0\104:\0\105.\0\106;\0";

static uint8_t op_scan(const char *p, uint8_t *len)
{
    const char *t = op_tab;
    while (*t) {
        uint8_t tok = (uint8_t)*t++;
        uint8_t n = 0;
        while (t[n] && p[n] == t[n]) n++;
        if (!t[n]) {
            *len = n;
            return tok;
        }
        while (*t) t++;
        t++;
    }
    return 0;
}

static void scan_name(MpTok *t)
{
    const char *start = lx.p;
    uint16_t len;
    lx.p++;
    while (ch_alnum(*lx.p)) lx.p++;
    len = (uint16_t)(lx.p - start);
    t->kind = keyword_kind(start, len);
    t->line = lx.line;
    t->text = start;
    t->len = len;
}

static void scan_number(MpTok *t)
{
    uint8_t is_float = 0;
    uint8_t overflow = 0;
    uint32_t ival = 0;
    float f = 0.0f;
    float scale = 1.0f;
    char kind = (char)(lx.p[1] | 0x20);

    /* based integer literals */
    if (lx.p[0] == '0' && (kind == 'x' || kind == 'b' || kind == 'o')) {
        int base = kind == 'x' ? 16 : kind == 'b' ? 2 : 8;
        int shift = kind == 'x' ? 4 : kind == 'b' ? 1 : 3;
        uint32_t limit = 0x7FFFFFFFu >> shift;
        uint8_t ndig = 0;
        lx.p += 2;
        for (;;) {
            int d;
            char c = *lx.p;
            if (kind == 'x') d = hex_val(c);
            else d = (c >= '0' && c <= '9') ? c - '0' : -1;
            if (d < 0 || d >= base) break;
            ndig++;
            if (ival > limit) overflow = 1;
            else ival = (ival << shift) + (uint32_t)d;
            lx.p++;
        }
        if (!ndig) {
            lex_fail(t, msg_invalid_number, lx.line);
            return;
        }
        if (ch_alnum(*lx.p)) {
            lex_fail(t, msg_invalid_number, lx.line);
            return;
        }
        if (overflow) {
            lex_fail(t, msg_integer_out_of_range, lx.line);
            return;
        }
        t->kind = TK_INT;
        t->ival = (int32_t)ival;
        t->line = lx.line;
        return;
    }

    while (ch_digit(*lx.p)) {
        int d = *lx.p - '0';
        f = f * 10.0f + (float)d;
        if (ival > 214748364u) {
            overflow = 1;
        } else {
            ival = ival * 10u + (uint32_t)d;
            if (ival > 2147483647u) overflow = 1;
        }
        lx.p++;
    }

    if (*lx.p == '.') {
        is_float = 1;
        lx.p++;
        while (ch_digit(*lx.p)) {
            f = f * 10.0f + (float)(*lx.p - '0');
            scale *= 10.0f;
            lx.p++;
        }
    }

    if (*lx.p == 'e' || *lx.p == 'E') {
        const char *err;
        is_float = 1;
        f /= scale;
        err = mp_parse_exponent(&lx.p, &f);
        if (err) {
            lex_fail(t, err, lx.line);
            return;
        }
    } else if (is_float) {
        f /= scale;
    }

    if (ch_alnum(*lx.p)) {
        lex_fail(t, msg_invalid_number, lx.line);
        return;
    }

    if (is_float) {
        t->kind = TK_FLOAT;
        t->fval = f;
        t->line = lx.line;
        return;
    }

    if (overflow) {
        lex_fail(t, msg_integer_out_of_range, lx.line);
        return;
    }
    t->kind = TK_INT;
    t->ival = (int32_t)ival;
    t->line = lx.line;
}

static int esc_val(char c)
{
    switch (c) {
    case 'n': return '\n';
    case 'r': return '\r';
    case 't': return '\t';
    case '\\': return '\\';
    case '\'': return '\'';
    case '"': return '"';
    case '0': return 0;
    case 'a': return '\a';
    case 'b': return '\b';
    case 'f': return '\f';
    case 'v': return '\v';
    default: return -1;
    }
}

static void scan_string(MpTok *t, uint8_t is_bytes)
{
    char q = *lx.p;
    uint16_t out = 0;
    uint16_t startline = lx.line;

    if (lx.p[1] == q && lx.p[2] == q) {
        lex_fail(t, "triple-quoted string not supported", startline);
        return;
    }
    lx.p++;

    for (;;) {
        char c = *lx.p;
        if (c == 0 || c == '\n' || c == '\r') {
            lex_fail(t, msg_unterminated_string, startline);
            return;
        }
        if (c == q) {
            lx.p++;
            break;
        }
        if (c == '\\') {
            char e;
            char outch = 0;
            lx.p++;
            e = *lx.p;
            if (e == 0) {
                lex_fail(t, msg_unterminated_string, startline);
                return;
            }
            if (e == '\n' || e == '\r') {
                /* escaped newline: line continuation, emits nothing */
                if (e == '\r') {
                    lx.p++;
                    if (*lx.p == '\n') lx.p++;
                } else {
                    lx.p++;
                }
                lx.line++;
                continue;
            }
            if (e == 'x') {
                int h1 = hex_val(lx.p[1]);
                int h2 = hex_val(lx.p[2]);
                if (h1 < 0 || h2 < 0) {
                    lex_fail(t, msg_invalid_escape_sequence, startline);
                    return;
                }
                outch = (char)((h1 << 4) | h2);
                lx.p += 3;
            } else if (e >= '0' && e <= '7') {
                uint16_t val = 0;
                uint8_t nd = 0;
                while (nd < 3u && *lx.p >= '0' && *lx.p <= '7') {
                    val = (uint16_t)(val * 8u + (uint16_t)(*lx.p - '0'));
                    lx.p++;
                    nd++;
                }
                outch = (char)(val & 0xFFu);
            } else {
                int v = esc_val(e);
                if (v < 0) {
                    /* Python keeps unknown escapes as backslash + character. */
                    if (out >= LEX_STRBUF_SIZE - 2) {
                        lex_fail(t, "string literal too long", startline);
                        return;
                    }
                    lex_strbuf[out++] = '\\';
                    lex_strbuf[out++] = e;
                    lx.p++;
                    continue;
                }
                outch = (char)v;
                lx.p++;
            }
            if (out >= LEX_STRBUF_SIZE - 1) {
                lex_fail(t, "string literal too long", startline);
                return;
            }
            lex_strbuf[out++] = outch;
            continue;
        }
        if (out >= LEX_STRBUF_SIZE - 1) {
            lex_fail(t, "string literal too long", startline);
            return;
        }
        lex_strbuf[out++] = c;
        lx.p++;
    }

    lex_strbuf[out] = 0;
    t->kind = is_bytes ? TK_BYTES : TK_STR;
    t->text = lex_strbuf;
    t->len = out;
    t->line = startline;
}

void mp_lex_init(const char *src)
{
    lx.p = src ? src : "";
    lx.line = 1;
    lx.indents[0] = 0;
    lx.nindent = 1;
    lx.at_bol = 1;
    lx.paren = 0;
    lx.pending_dedent = 0;
    lx.err = 0;
}

void mp_lex_next(MpTok *t)
{
    t->kind = TK_EOF;
    t->line = lx.line;
    t->text = 0;
    t->len = 0;
    t->ival = 0;
    t->fval = 0.0f;

    if (lx.err) return;

    for (;;) {
        if (lx.pending_dedent) {
            lx.pending_dedent--;
            t->kind = TK_DEDENT;
            t->line = lx.line;
            return;
        }

        /* Process indentation at the beginning of a logical line. */
        if (lx.at_bol && lx.paren == 0) {
            const char *q = lx.p;
            uint16_t col = 0;
            while (*q == ' ' || *q == '\t' || *q == '\f') {
                if (*q == '\t') col = (uint16_t)(((col / 8u) + 1u) * 8u);
                else if (*q == ' ') col++;
                q++;
            }
            if (*q == '#') {
                while (*q && *q != '\n' && *q != '\r') q++;
            }
            if (*q == '\n' || *q == '\r') {
                lx.p = q + 1;
                if (*q == '\r' && *lx.p == '\n') lx.p++;
                lx.line++;
                continue;
            }
            lx.p = q;
            if (*q != 0) {
                lx.at_bol = 0;
                if (col > lx.indents[lx.nindent - 1]) {
                    if (lx.nindent >= LEX_MAX_INDENT) {
                        lex_err("too many indentation levels");
                        t->line = lx.line;
                        return;
                    }
                    lx.indents[lx.nindent++] = col;
                    t->kind = TK_INDENT;
                    t->line = lx.line;
                    return;
                }
                if (col < lx.indents[lx.nindent - 1]) {
                    uint8_t popped = 0;
                    while (lx.nindent > 1 &&
                           lx.indents[lx.nindent - 1] > col) {
                        lx.nindent--;
                        popped++;
                    }
                    if (lx.indents[lx.nindent - 1] != col) {
                        lex_err("unindent does not match any outer indentation level");
                        t->line = lx.line;
                        return;
                    }
                    if (popped > 1) lx.pending_dedent = (uint8_t)(popped - 1);
                    t->kind = TK_DEDENT;
                    t->line = lx.line;
                    return;
                }
            }
        }

        /* Skip whitespace and backslash line continuations. */
        for (;;) {
            char c = *lx.p;
            if (c == ' ' || c == '\t' || c == '\f') {
                lx.p++;
                continue;
            }
            if (c == '\\') {
                if (lx.p[1] == '\n') {
                    lx.p += 2;
                    lx.line++;
                    continue;
                }
                if (lx.p[1] == '\r') {
                    lx.p += 2;
                    if (*lx.p == '\n') lx.p++;
                    lx.line++;
                    continue;
                }
            }
            break;
        }

        {
            char c = *lx.p;

            if (c == 0) {
                if (!lx.at_bol) {
                    lx.at_bol = 1;
                    t->kind = TK_NEWLINE;
                    t->line = lx.line;
                    return;
                }
                if (lx.nindent > 1) {
                    lx.nindent--;
                    t->kind = TK_DEDENT;
                    t->line = lx.line;
                    return;
                }
                t->kind = TK_EOF;
                t->line = lx.line;
                return;
            }

            if (c == '#') {
                while (*lx.p && *lx.p != '\n' && *lx.p != '\r') lx.p++;
                continue;
            }

            if (c == '\n' || c == '\r') {
                uint16_t nl = lx.line;
                if (c == '\r') {
                    lx.p++;
                    if (*lx.p == '\n') lx.p++;
                } else {
                    lx.p++;
                }
                lx.line++;
                if (lx.paren > 0) {
                    lx.at_bol = 0;
                    continue;
                }
                lx.at_bol = 1;
                t->kind = TK_NEWLINE;
                t->line = nl;
                return;
            }

            if (ch_digit(c) || (c == '.' && ch_digit(lx.p[1]))) {
                scan_number(t);
                return;
            }
            if (ch_alpha(c)) {
                if ((c == 'b' || c == 'B') &&
                    (lx.p[1] == '\'' || lx.p[1] == '"')) {
                    lx.p++;
                    scan_string(t, 1u);
                    return;
                }
                scan_name(t);
                return;
            }
            if (c == '\'' || c == '"') {
                scan_string(t, 0u);
                return;
            }

            t->line = lx.line;
            {
                uint8_t n = 0;
                uint8_t kind = op_scan(lx.p, &n);
                if (kind) {
                    t->kind = kind;
                    lx.p += n;
                    if (kind == TK_LPAREN || kind == TK_LBRACK ||
                        kind == TK_LBRACE) {
                        if (lx.paren < 255) lx.paren++;
                    } else if (kind == TK_RPAREN || kind == TK_RBRACK ||
                               kind == TK_RBRACE) {
                        if (lx.paren > 0) lx.paren--;
                    }
                    return;
                }
            }
            lex_err(msg_unexpected_character);
            return;
        }
    }
}
