/*
 * Recursive-descent parser for the STC32G MicroPython-compatible subset.
 *
 * All AST nodes and strings are allocated in the AST arena. Statement lists
 * are linked through MpNode.next; container element lists also use next as
 * documented in mp_ast.h.
 */
#include "mp_ast.h"
#include "mp_lexer.h"

#if defined(__C251__)
#pragma FUNCTIONS (reentrant)   /* recursive-descent parser recurses deeply */
#endif

char     mp_parse_error[96];
uint16_t mp_parse_errline;

#define MP_PARSE_MAX_DEPTH 32
#define MP_PARSE_MAX_NAMES 32

static MpTok   cur;
static uint8_t expr_depth;
static uint8_t stmt_depth;
static MpNode *pending_atom;
static char   *tmp_names[MP_PARSE_MAX_NAMES];
static char   *tmp_as[MP_PARSE_MAX_NAMES];

/* ------------------------------------------------------------------------- */
/* Basic helpers                                                             */
/* ------------------------------------------------------------------------- */
static void set_err(uint16_t line, const char *msg)
{
    uint16_t i = 0;
    if (mp_parse_error[0]) return;
    while (msg[i] && i < 95) {
        mp_parse_error[i] = msg[i];
        i++;
    }
    mp_parse_error[i] = 0;
    mp_parse_errline = line;
}

static int failed(void)
{
    return mp_parse_error[0] != 0;
}

static void advance(void)
{
    mp_lex_next(&cur);
}

static MpNode *node_new(uint8_t kind, uint16_t line)
{
    MpNode *n = (MpNode *)mp_arena_alloc((uint32_t)sizeof(MpNode));
    uint8_t *p;
    uint16_t i;
    uint16_t sz = (uint16_t)sizeof(MpNode);
    if (!n) {
        set_err(line, msg_out_of_memory);
        return 0;
    }
    p = (uint8_t *)n;
    for (i = 0; i < sz; i++) p[i] = 0;
    n->kind = kind;
    n->line = line;
    return n;
}

static MpNode *mk_node(uint8_t kind, uint8_t op, MpNode *a, MpNode *b,
                       uint16_t line)
{
    MpNode *n = node_new(kind, line);
    if (!n) return 0;
    n->op = op;
    n->a = a;
    n->b = b;
    return n;
}

static char *dup_tok(const MpTok *t)
{
    char *s = mp_arena_strndup(t->text, t->len);
    if (!s) set_err(t->line, msg_out_of_memory);
    return s;
}

static char **alloc_names(uint16_t n)
{
    char **arr = (char **)mp_arena_alloc((uint32_t)n * (uint32_t)sizeof(char *));
    if (!arr) set_err(cur.line, msg_out_of_memory);
    return arr;
}

static int expect_kind(uint8_t k, const char *msg)
{
    if (cur.kind != k) {
        set_err(cur.line, msg);
        return 0;
    }
    advance();
    return 1;
}

static void link_node(MpNode **head, MpNode **tail, MpNode *n)
{
    if (*head) (*tail)->next = n;
    else *head = n;
    *tail = n;
}

static void append_chain(MpNode **head, MpNode **tail, MpNode *chain)
{
    MpNode *t;
    if (!chain) return;
    if (!*head) *head = chain;
    else (*tail)->next = chain;
    t = chain;
    while (t->next) t = t->next;
    *tail = t;
}

/* ------------------------------------------------------------------------- */
/* Expression parser                                                         */
/* ------------------------------------------------------------------------- */
static MpNode *parse_expr(void);

static MpNode *parse_atom(void)
{
    MpNode *n;
    uint16_t line = cur.line;

    if (pending_atom) {
        n = pending_atom;
        pending_atom = 0;
        return n;
    }
    if (failed()) return 0;

    switch (cur.kind) {
    case TK_INT:
        n = node_new(N_INT, line);
        if (!n) return 0;
        n->value.i = cur.ival;
        advance();
        return n;

    case TK_FLOAT:
        n = node_new(N_FLOAT, line);
        if (!n) return 0;
        n->value.f = cur.fval;
        advance();
        return n;

    case TK_STR: {
        uint16_t len = cur.len;
        char *s = dup_tok(&cur);
        if (!s) return 0;
        n = node_new(N_STR, line);
        if (!n) return 0;
        n->value.s = s;
        n->slen = len;
        advance();
        return n;
    }

    case TK_BYTES: {
        uint16_t len = cur.len;
        char *s = dup_tok(&cur);
        if (!s) return 0;
        n = node_new(N_BYTES, line);
        if (!n) return 0;
        n->value.s = s;
        n->slen = len;
        advance();
        return n;
    }

    case TK_NAME: {
        char *s = dup_tok(&cur);
        if (!s) return 0;
        n = node_new(N_NAME, line);
        if (!n) return 0;
        n->name = s;
        advance();
        return n;
    }

    case TK_TRUE:
    case TK_FALSE:
        n = node_new(N_BOOL, line);
        if (!n) return 0;
        n->value.i = cur.kind == TK_TRUE;
        advance();
        return n;

    case TK_NONE:
        n = node_new(N_NONE, line);
        if (!n) return 0;
        advance();
        return n;

    case TK_LPAREN: {
        MpNode *first;
        advance();
        if (cur.kind == TK_RPAREN) {
            advance();
            return node_new(N_TUPLE, line);
        }
        first = parse_expr();
        if (!first) return 0;
        if (cur.kind != TK_COMMA) {
            if (!expect_kind(TK_RPAREN, "expected ')'")) return 0;
            return first;
        }
        {
            MpNode *head = first;
            MpNode *tail = first;
            while (cur.kind == TK_COMMA) {
                MpNode *e;
                advance();
                if (cur.kind == TK_RPAREN) break;
                e = parse_expr();
                if (!e) return 0;
                tail->next = e;
                tail = e;
            }
            if (!expect_kind(TK_RPAREN, "expected ')'")) return 0;
            return mk_node(N_TUPLE, 0, head, 0, line);
        }
    }

    case TK_LBRACK: {
        MpNode *head = 0;
        MpNode *tail = 0;
        advance();
        if (cur.kind == TK_RBRACK) {
            advance();
            return mk_node(N_LIST, 0, 0, 0, line);
        }
        for (;;) {
            MpNode *e = parse_expr();
            if (!e) return 0;
            link_node(&head, &tail, e);
            if (cur.kind == TK_COMMA) {
                advance();
                if (cur.kind == TK_RBRACK) break;
                continue;
            }
            break;
        }
        if (!expect_kind(TK_RBRACK, "expected ']'")) return 0;
        return mk_node(N_LIST, 0, head, 0, line);
    }

    case TK_LBRACE: {
        MpNode *head = 0;
        MpNode *tail = 0;
        advance();
        if (cur.kind == TK_RBRACE) {
            advance();
            return mk_node(N_DICT, 0, 0, 0, line);
        }
        for (;;) {
            MpNode *k = parse_expr();
            MpNode *v;
            if (!k) return 0;
            if (!expect_kind(TK_COLON, "expected ':'")) return 0;
            v = parse_expr();
            if (!v) return 0;
            link_node(&head, &tail, k);
            link_node(&head, &tail, v);
            if (cur.kind == TK_COMMA) {
                advance();
                if (cur.kind == TK_RBRACE) break;
                continue;
            }
            break;
        }
        if (!expect_kind(TK_RBRACE, "expected '}'")) return 0;
        return mk_node(N_DICT, 0, head, 0, line);
    }

    default:
        set_err(cur.line, msg_invalid_syntax);
        return 0;
    }
}

static MpNode *parse_subscript(MpNode *obj, uint16_t line)
{
    MpNode *start = 0;
    MpNode *stop = 0;
    MpNode *step = 0;
    MpNode *n;

    if (cur.kind != TK_COLON) {
        start = parse_expr();
        if (!start) return 0;
        if (cur.kind != TK_COLON) {
            if (!expect_kind(TK_RBRACK, "expected ']'")) return 0;
            return mk_node(N_SUB, 0, obj, start, line);
        }
    }
    /* slice: [start:stop:step] */
    advance(); /* ':' */
    if (cur.kind != TK_COLON && cur.kind != TK_RBRACK) {
        stop = parse_expr();
        if (!stop) return 0;
    }
    if (cur.kind == TK_COLON) {
        advance();
        if (cur.kind != TK_RBRACK) {
            step = parse_expr();
            if (!step) return 0;
        }
    }
    if (!expect_kind(TK_RBRACK, "expected ']'")) return 0;
    n = mk_node(N_SLICE, 0, obj, start, line);
    if (!n) return 0;
    n->c = stop;
    n->d = step;
    return n;
}

static MpNode *parse_call(MpNode *callee, uint16_t line)
{
    MpNode *head = 0;
    MpNode *tail = 0;
    MpNode *call;

    advance(); /* consume '(' */

    if (cur.kind != TK_RPAREN) {
        for (;;) {
            MpNode *arg = 0;
            if (failed()) return 0;
            if (cur.kind == TK_STAR || cur.kind == TK_DSTAR) {
                set_err(cur.line, "unsupported syntax");
                return 0;
            }
            if (cur.kind == TK_NAME) {
                uint16_t nline = cur.line;
                char *nm = dup_tok(&cur);
                if (!nm) return 0;
                advance();
                if (failed()) return 0;
                if (cur.kind == TK_ASSIGN) {
                    MpNode *val;
                    advance();
                    val = parse_expr();
                    if (!val) return 0;
                    arg = mk_node(N_KWARG, 0, val, 0, nline);
                    if (!arg) return 0;
                    arg->name = nm;
                } else {
                    MpNode *an = node_new(N_NAME, nline);
                    if (!an) return 0;
                    an->name = nm;
                    pending_atom = an;
                    arg = parse_expr();
                    if (!arg) {
                        pending_atom = 0;
                        return 0;
                    }
                }
            } else {
                arg = parse_expr();
                if (!arg) return 0;
            }
            link_node(&head, &tail, arg);

            if (cur.kind == TK_COMMA) {
                advance();
                if (cur.kind == TK_RPAREN) break;
                continue;
            }
            break;
        }
        if (!expect_kind(TK_RPAREN, "expected ')'")) return 0;
    } else {
        advance();
    }

    call = mk_node(N_CALL, 0, callee, head, line);
    return call;
}

static MpNode *parse_postfix(void)
{
    MpNode *n = parse_atom();
    if (!n) return 0;

    for (;;) {
        if (failed()) return 0;
        if (cur.kind == TK_LPAREN) {
            uint16_t line = cur.line;
            n = parse_call(n, line);
            if (!n) return 0;
        } else if (cur.kind == TK_DOT) {
            uint16_t line;
            char *name;
            MpNode *a;
            advance();
            if (cur.kind != TK_NAME) {
                set_err(cur.line, "expected name");
                return 0;
            }
            line = cur.line;
            name = dup_tok(&cur);
            if (!name) return 0;
            a = mk_node(N_ATTR, 0, n, 0, line);
            if (!a) return 0;
            a->name = name;
            advance();
            n = a;
        } else if (cur.kind == TK_LBRACK) {
            uint16_t line = cur.line;
            advance();
            n = parse_subscript(n, line);
            if (!n) return 0;
        } else {
            break;
        }
    }
    return n;
}

static MpNode *parse_unary(void);

static MpNode *parse_power(void)
{
    MpNode *l = parse_postfix();
    if (l && cur.kind == TK_DSTAR) {
        uint16_t line = cur.line;
        MpNode *r;
        advance();
        r = parse_unary();
        if (!r) return 0;
        l = mk_node(N_BINARY, OP_POW, l, r, line);
    }
    return l;
}

static MpNode *parse_unary(void)
{
    uint8_t op = 0;
    uint16_t line = cur.line;

    /* parse_call() pre-consumes a leading NAME for keyword-argument
     * detection and stores it in pending_atom.  It must win over a
     * following '+'/'-'/'~' which is then a binary operator. */
    if (pending_atom) {
        return parse_power();
    }

    if (cur.kind == TK_PLUS) op = OP_POS;
    else if (cur.kind == TK_MINUS) op = OP_NEG;
    else if (cur.kind == TK_TILDE) op = OP_INVERT;

    if (op) {
        MpNode *a;
        if (expr_depth >= MP_PARSE_MAX_DEPTH) {
            set_err(cur.line, "expression too complex");
            return 0;
        }
        expr_depth++;
        advance();
        a = parse_unary();
        expr_depth--;
        if (!a) return 0;
        return mk_node(N_UNARY, op, a, 0, line);
    }
    return parse_power();
}

static MpNode *parse_term(void)
{
    MpNode *l = parse_unary();
    for (;;) {
        uint8_t op;
        uint16_t line = cur.line;
        MpNode *r;
        if (!l) return 0;
        if (cur.kind == TK_STAR) op = OP_MUL;
        else if (cur.kind == TK_SLASH) op = OP_DIV;
        else if (cur.kind == TK_DSLASH) op = OP_FLOORDIV;
        else if (cur.kind == TK_PERCENT) op = OP_MOD;
        else break;
        advance();
        r = parse_unary();
        if (!r) return 0;
        l = mk_node(N_BINARY, op, l, r, line);
    }
    return l;
}

static MpNode *parse_arith(void)
{
    MpNode *l = parse_term();
    for (;;) {
        uint8_t op;
        uint16_t line = cur.line;
        MpNode *r;
        if (!l) return 0;
        if (cur.kind == TK_PLUS) op = OP_ADD;
        else if (cur.kind == TK_MINUS) op = OP_SUB;
        else break;
        advance();
        r = parse_term();
        if (!r) return 0;
        l = mk_node(N_BINARY, op, l, r, line);
    }
    return l;
}

static MpNode *parse_shift(void)
{
    MpNode *l = parse_arith();
    for (;;) {
        uint8_t op;
        uint16_t line = cur.line;
        MpNode *r;
        if (!l) return 0;
        if (cur.kind == TK_LSHIFT) op = OP_SHL;
        else if (cur.kind == TK_RSHIFT) op = OP_SHR;
        else break;
        advance();
        r = parse_arith();
        if (!r) return 0;
        l = mk_node(N_BINARY, op, l, r, line);
    }
    return l;
}

static MpNode *parse_bitand(void)
{
    MpNode *l = parse_shift();
    while (l && cur.kind == TK_AMP) {
        uint16_t line = cur.line;
        MpNode *r;
        advance();
        r = parse_shift();
        if (!r) return 0;
        l = mk_node(N_BINARY, OP_BITAND, l, r, line);
    }
    return l;
}

static MpNode *parse_bitxor(void)
{
    MpNode *l = parse_bitand();
    while (l && cur.kind == TK_CARET) {
        uint16_t line = cur.line;
        MpNode *r;
        advance();
        r = parse_bitand();
        if (!r) return 0;
        l = mk_node(N_BINARY, OP_BITXOR, l, r, line);
    }
    return l;
}

static MpNode *parse_bitor(void)
{
    MpNode *l = parse_bitxor();
    while (l && cur.kind == TK_PIPE) {
        uint16_t line = cur.line;
        MpNode *r;
        advance();
        r = parse_bitxor();
        if (!r) return 0;
        l = mk_node(N_BINARY, OP_BITOR, l, r, line);
    }
    return l;
}

static MpNode *parse_comparison(void)
{
    MpNode *l = parse_bitor();
    if (!l) return 0;
    for (;;) {
        uint8_t op = 0;
        uint16_t line = cur.line;
        MpNode *r;

        if (cur.kind == TK_EQ) { op = OP_EQ; advance(); }
        else if (cur.kind == TK_NE) { op = OP_NE; advance(); }
        else if (cur.kind == TK_LT) { op = OP_LT; advance(); }
        else if (cur.kind == TK_LE) { op = OP_LE; advance(); }
        else if (cur.kind == TK_GT) { op = OP_GT; advance(); }
        else if (cur.kind == TK_GE) { op = OP_GE; advance(); }
        else if (cur.kind == TK_IN) { op = OP_IN; advance(); }
        else if (cur.kind == TK_NOT) {
            advance();
            if (cur.kind != TK_IN) {
                set_err(cur.line, "expected 'in'");
                return 0;
            }
            advance();
            op = OP_NOT_IN;
        } else if (cur.kind == TK_IS) {
            advance();
            if (cur.kind == TK_NOT) {
                advance();
                op = OP_IS_NOT;
            } else {
                op = OP_IS;
            }
        } else {
            break;
        }

        r = parse_bitor();
        if (!r) return 0;
        l = mk_node(N_COMPARE, op, l, r, line);
        if (!l) return 0;
    }
    return l;
}

static MpNode *parse_not(void)
{
    if (pending_atom) {
        return parse_comparison();
    }
    if (cur.kind == TK_NOT) {
        uint16_t line = cur.line;
        MpNode *a;
        if (expr_depth >= MP_PARSE_MAX_DEPTH) {
            set_err(cur.line, "expression too complex");
            return 0;
        }
        expr_depth++;
        advance();
        a = parse_not();
        expr_depth--;
        if (!a) return 0;
        return mk_node(N_UNARY, OP_NOT, a, 0, line);
    }
    return parse_comparison();
}

static MpNode *parse_and(void)
{
    MpNode *l = parse_not();
    while (l && cur.kind == TK_AND) {
        uint16_t line = cur.line;
        MpNode *r;
        advance();
        r = parse_not();
        if (!r) return 0;
        l = mk_node(N_BOOLOP, OP_AND, l, r, line);
    }
    return l;
}

static MpNode *parse_or(void)
{
    MpNode *l = parse_and();
    while (l && cur.kind == TK_OR) {
        uint16_t line = cur.line;
        MpNode *r;
        advance();
        r = parse_and();
        if (!r) return 0;
        l = mk_node(N_BOOLOP, OP_OR, l, r, line);
    }
    return l;
}

static MpNode *parse_ternary(void)
{
    MpNode *base;
    if (expr_depth >= MP_PARSE_MAX_DEPTH) {
        set_err(cur.line, "expression too complex");
        return 0;
    }
    expr_depth++;
    base = parse_or();
    if (base && cur.kind == TK_IF) {
        uint16_t line = cur.line;
        MpNode *cond;
        advance();
        cond = parse_or();
        if (!cond) {
            base = 0;
        } else if (cur.kind != TK_ELSE) {
            set_err(cur.line, "expected 'else'");
            base = 0;
        } else {
            MpNode *els;
            advance();
            els = parse_ternary();
            if (!els) base = 0;
            else {
                MpNode *n = mk_node(N_TERNARY, 0, cond, base, line);
                if (n) n->c = els;
                base = n;
            }
        }
    }
    expr_depth--;
    return base;
}

static MpNode *parse_expr(void)
{
    MpNode *r;
    if (expr_depth >= MP_PARSE_MAX_DEPTH) {
        set_err(cur.line, "expression too complex");
        return 0;
    }
    expr_depth++;
    r = parse_ternary();
    expr_depth--;
    return r;
}

static int tuple_stop_tok(void)
{
    switch (cur.kind) {
    case TK_NEWLINE:
    case TK_SEMI:
    case TK_EOF:
    case TK_DEDENT:
    case TK_ASSIGN:
    case TK_COLON:
        return 1;
    default:
        return 0;
    }
}

/*
 * Expression list used for assignment targets/values, return values and
 * expression statements.  A comma separates tuple elements; a trailing comma
 * produces a one/multi element N_TUPLE as well.
 */
static MpNode *parse_expr_list(void)
{
    MpNode *first = parse_expr();
    MpNode *head;
    MpNode *tail;

    if (!first) return 0;
    if (cur.kind != TK_COMMA) return first;

    head = first;
    tail = first;
    while (cur.kind == TK_COMMA) {
        MpNode *e;
        advance();
        if (tuple_stop_tok()) break;
        e = parse_expr();
        if (!e) return 0;
        tail->next = e;
        tail = e;
    }
    return mk_node(N_TUPLE, 0, head, 0, first->line);
}

/* ------------------------------------------------------------------------- */
/* Assignment                                                                */
/* ------------------------------------------------------------------------- */
static int is_target(MpNode *n)
{
    if (!n) return 0;
    if (n->kind == N_NAME || n->kind == N_SUB) return 1;
    if (n->kind == N_TUPLE || n->kind == N_LIST) {
        MpNode *e = n->a;
        if (!e) return 0;
        while (e) {
            if (!is_target(e)) return 0;
            e = e->next;
        }
        return 1;
    }
    return 0;
}

static int is_del_target(MpNode *n)
{
    if (!n) return 0;
    if (n->kind == N_NAME || n->kind == N_SUB || n->kind == N_ATTR) return 1;
    if (n->kind == N_TUPLE || n->kind == N_LIST) {
        MpNode *e = n->a;
        if (!e) return 0;
        while (e) {
            if (!is_del_target(e)) return 0;
            e = e->next;
        }
        return 1;
    }
    return 0;
}

static uint8_t aug_op(uint8_t kind)
{
    switch (kind) {
    case TK_PLUSEQ: return OP_ADD;
    case TK_MINUSEQ: return OP_SUB;
    case TK_STAREQ: return OP_MUL;
    case TK_SLASHEQ: return OP_DIV;
    case TK_DSLASHEQ: return OP_FLOORDIV;
    case TK_PERCENTEQ: return OP_MOD;
    case TK_ANDEQ: return OP_BITAND;
    case TK_OREQ: return OP_BITOR;
    case TK_XOREQ: return OP_BITXOR;
    case TK_SHLEQ: return OP_SHL;
    case TK_SHREQ: return OP_SHR;
    default: return 0;
    }
}

static MpNode *parse_assign(uint8_t allow_aug)
{
    MpNode *lhs = parse_expr_list();
    if (!lhs) return 0;

    if (cur.kind == TK_ASSIGN || (allow_aug && aug_op(cur.kind))) {
        uint16_t aline = cur.line;
        uint8_t op = 0;
        MpNode *rhs;
        if (!is_target(lhs)) {
            set_err(aline, "invalid assignment target");
            return 0;
        }
        if (cur.kind == TK_ASSIGN) {
            advance();
            rhs = parse_assign(0);
        } else {
            op = aug_op(cur.kind);
            advance();
            rhs = parse_expr();
        }
        if (!rhs) return 0;
        return mk_node(N_ASSIGN, op, lhs, rhs, aline);
    }
    return lhs;
}

/* ------------------------------------------------------------------------- */
/* Statements                                                                */
/* ------------------------------------------------------------------------- */
static MpNode *parse_suite(void);
static MpNode *parse_statement(void);

static MpNode *parse_simple_stmt(void)
{
    uint16_t line = cur.line;
    MpNode *n;

    switch (cur.kind) {
    case TK_BREAK:
    case TK_CONTINUE:
    case TK_PASS:
        n = node_new((uint8_t)(cur.kind + 9), line);
        advance();
        return n;

    case TK_RAISE:
        advance();
        n = node_new(N_RAISE, line);
        if (!n) return 0;
        if (cur.kind != TK_NEWLINE && cur.kind != TK_SEMI &&
            cur.kind != TK_EOF && cur.kind != TK_DEDENT) {
            n->a = parse_expr();
            if (!n->a) return 0;
        }
        return n;

    case TK_ASSERT:
        advance();
        n = node_new(N_ASSERT, line);
        if (!n) return 0;
        n->a = parse_expr();
        if (!n->a) return 0;
        if (cur.kind == TK_COMMA) {
            advance();
            if (failed()) return 0;
            n->b = parse_expr();
            if (!n->b) return 0;
        }
        return n;

    case TK_DEL: {
        MpNode *target;
        advance();
        target = parse_expr_list();
        if (!target) return 0;
        if (!is_del_target(target)) {
            set_err(line, "invalid delete target");
            return 0;
        }
        n = node_new(N_DEL, line);
        if (!n) return 0;
        n->a = target;
        return n;
    }

    case TK_RETURN:
        advance();
        n = node_new(N_RETURN, line);
        if (!n) return 0;
        if (cur.kind != TK_NEWLINE && cur.kind != TK_SEMI &&
            cur.kind != TK_EOF && cur.kind != TK_DEDENT) {
            n->a = parse_expr_list();
            if (!n->a) return 0;
        }
        return n;

    case TK_GLOBAL: {
        uint16_t count = 0;
        uint16_t i;
        advance();
        for (;;) {
            char *nm;
            if (cur.kind != TK_NAME) {
                set_err(cur.line, "expected name");
                return 0;
            }
            if (count >= MP_PARSE_MAX_NAMES) {
                set_err(cur.line, "too many names");
                return 0;
            }
            nm = dup_tok(&cur);
            if (!nm) return 0;
            tmp_names[count++] = nm;
            advance();
            if (failed()) return 0;
            if (cur.kind == TK_COMMA) {
                advance();
                continue;
            }
            break;
        }
        n = node_new(N_GLOBAL, line);
        if (!n) return 0;
        n->names = alloc_names(count);
        if (!n->names) return 0;
        for (i = 0; i < count; i++) n->names[i] = tmp_names[i];
        n->nnames = count;
        return n;
    }

    case TK_IMPORT: {
        MpNode *head = 0;
        MpNode *tail = 0;
        advance();
        for (;;) {
            uint16_t mline;
            char *mod;
            char *alias = 0;
            MpNode *imp;
            if (cur.kind != TK_NAME) {
                set_err(cur.line, "expected name");
                return 0;
            }
            mline = cur.line;
            mod = dup_tok(&cur);
            if (!mod) return 0;
            advance();
            if (failed()) return 0;
            if (cur.kind == TK_AS) {
                advance();
                if (cur.kind != TK_NAME) {
                    set_err(cur.line, "expected name");
                    return 0;
                }
                alias = dup_tok(&cur);
                if (!alias) return 0;
                advance();
            }
            imp = node_new(N_IMPORT, mline);
            if (!imp) return 0;
            imp->name = mod;
            if (alias) {
                imp->as_names = alloc_names(1);
                if (!imp->as_names) return 0;
                imp->as_names[0] = alias;
            }
            link_node(&head, &tail, imp);
            if (cur.kind == TK_COMMA) {
                advance();
                continue;
            }
            break;
        }
        return head;
    }

    case TK_FROM: {
        uint16_t count = 0;
        uint16_t i;
        char *mod;
        advance();
        if (cur.kind != TK_NAME) {
            set_err(cur.line, "expected name");
            return 0;
        }
        mod = dup_tok(&cur);
        if (!mod) return 0;
        advance();
        if (!expect_kind(TK_IMPORT, "expected 'import'")) return 0;
        for (;;) {
            char *nm;
            char *as = 0;
            if (cur.kind != TK_NAME) {
                set_err(cur.line, "expected name");
                return 0;
            }
            if (count >= MP_PARSE_MAX_NAMES) {
                set_err(cur.line, "too many names");
                return 0;
            }
            nm = dup_tok(&cur);
            if (!nm) return 0;
            advance();
            if (failed()) return 0;
            if (cur.kind == TK_AS) {
                advance();
                if (cur.kind != TK_NAME) {
                    set_err(cur.line, "expected name");
                    return 0;
                }
                as = dup_tok(&cur);
                if (!as) return 0;
                advance();
            }
            tmp_names[count] = nm;
            tmp_as[count] = as;
            count++;
            if (cur.kind == TK_COMMA) {
                advance();
                continue;
            }
            break;
        }
        n = node_new(N_FROM_IMPORT, line);
        if (!n) return 0;
        n->name = mod;
        n->nnames = count;
        n->names = alloc_names(count);
        if (!n->names) return 0;
        n->as_names = alloc_names(count);
        if (!n->as_names) return 0;
        for (i = 0; i < count; i++) {
            n->names[i] = tmp_names[i];
            n->as_names[i] = tmp_as[i];
        }
        return n;
    }

    default:
        return parse_assign(1);
    }
}

static MpNode *parse_simple_stmt_line(void)
{
    MpNode *head = 0;
    MpNode *tail = 0;

    for (;;) {
        MpNode *s;
        if (failed()) return 0;
        s = parse_simple_stmt();
        if (!s) return 0;
        append_chain(&head, &tail, s);
        if (cur.kind == TK_SEMI) {
            advance();
            if (failed()) return 0;
            if (cur.kind == TK_NEWLINE || cur.kind == TK_EOF ||
                cur.kind == TK_DEDENT) {
                break;
            }
            continue;
        }
        break;
    }
    if (cur.kind == TK_NEWLINE) {
        advance();
    } else if (cur.kind == TK_EOF || cur.kind == TK_DEDENT) {
        /* tolerate missing final newline */
    } else {
        set_err(cur.line, msg_invalid_syntax);
        return 0;
    }
    return head;
}

static MpNode *parse_stmt_list(void)
{
    MpNode *head = 0;
    MpNode *tail = 0;

    for (;;) {
        MpNode *s;
        if (failed()) break;
        if (cur.kind == TK_EOF || cur.kind == TK_DEDENT) break;
        if (cur.kind == TK_NEWLINE) {
            advance();
            continue;
        }
        s = parse_statement();
        if (!s) {
            if (!failed()) set_err(cur.line, msg_invalid_syntax);
            break;
        }
        append_chain(&head, &tail, s);
    }
    return head;
}

static MpNode *parse_suite(void)
{
    if (cur.kind == TK_NEWLINE) {
        MpNode *body;
        advance();
        if (failed()) return 0;
        if (cur.kind != TK_INDENT) {
            set_err(cur.line, msg_expected_an_indented_block);
            return 0;
        }
        advance();
        if (failed()) return 0;
        body = parse_stmt_list();
        if (failed()) return 0;
        if (!body) {
            set_err(cur.line, msg_expected_an_indented_block);
            return 0;
        }
        if (cur.kind == TK_DEDENT) advance();
        /* EOF with remaining dedents popped by lexer; tolerate cur == EOF */
        return body;
    }
    return parse_simple_stmt_line();
}

static MpNode *parse_if(void)
{
    uint16_t line = cur.line;
    MpNode *cond;
    MpNode *body;
    MpNode *root;
    MpNode *tail;

    advance();
    cond = parse_expr();
    if (!cond) return 0;
    if (!expect_kind(TK_COLON, "expected ':'")) return 0;
    body = parse_suite();
    if (!body) return 0;

    root = mk_node(N_IF, 0, cond, body, line);
    if (!root) return 0;
    tail = root;

    while (!failed() && cur.kind == TK_ELIF) {
        uint16_t eline = cur.line;
        MpNode *ec;
        MpNode *eb;
        MpNode *en;
        advance();
        ec = parse_expr();
        if (!ec) return 0;
        if (!expect_kind(TK_COLON, "expected ':'")) return 0;
        eb = parse_suite();
        if (!eb) return 0;
        en = mk_node(N_IF, 0, ec, eb, eline);
        if (!en) return 0;
        tail->c = en;
        tail = en;
    }

    if (!failed() && cur.kind == TK_ELSE) {
        MpNode *ebody;
        advance();
        if (!expect_kind(TK_COLON, "expected ':'")) return 0;
        ebody = parse_suite();
        if (!ebody) return 0;
        tail->c = ebody;
    }
    return root;
}

static MpNode *parse_while(void)
{
    uint16_t line = cur.line;
    MpNode *cond;
    MpNode *body;

    advance();
    cond = parse_expr();
    if (!cond) return 0;
    if (!expect_kind(TK_COLON, "expected ':'")) return 0;
    body = parse_suite();
    if (!body) return 0;
    return mk_node(N_WHILE, 0, cond, body, line);
}

/* Target list of a for statement.  Uses parse_postfix() so a following
 * 'in' keyword is not consumed as a comparison operator. */
static MpNode *parse_for_target(void)
{
    MpNode *first;
    MpNode *head;
    MpNode *tail;

    first = parse_postfix();
    if (!first) return 0;
    if (cur.kind != TK_COMMA) return first;
    head = first;
    tail = first;
    while (cur.kind == TK_COMMA) {
        MpNode *e;
        advance();
        if (failed()) return 0;
        if (cur.kind == TK_IN || cur.kind == TK_COLON) {
            set_err(cur.line, "expected target");
            return 0;
        }
        e = parse_postfix();
        if (!e) return 0;
        tail->next = e;
        tail = e;
    }
    return mk_node(N_TUPLE, 0, head, 0, first->line);
}

static MpNode *parse_for(void)
{
    uint16_t line = cur.line;
    char *name = 0;
    MpNode *target;
    MpNode *iter;
    MpNode *body;
    MpNode *n;

    advance();
    target = parse_for_target();
    if (!target) return 0;
    if (!is_target(target)) {
        set_err(line, "invalid for-loop target");
        return 0;
    }
    if (target->kind == N_NAME) {
        name = target->name;
    }
    if (!expect_kind(TK_IN, "expected 'in'")) return 0;
    iter = parse_expr_list();
    if (!iter) return 0;
    if (!expect_kind(TK_COLON, "expected ':'")) return 0;
    body = parse_suite();
    if (!body) return 0;
    n = mk_node(N_FOR, 0, iter, body, line);
    if (!n) return 0;
    n->name = name;
    n->d = target;
    return n;
}

static MpNode *parse_def(void)
{
    uint16_t line = cur.line;
    char *fname;
    uint16_t count = 0;
    uint16_t i;
    MpNode *n;
    MpNode *body;
    MpNode *defhead = 0;
    MpNode *deftail = 0;
    uint16_t ndefs = 0;

    advance();
    if (cur.kind != TK_NAME) {
        set_err(cur.line, "expected name");
        return 0;
    }
    fname = dup_tok(&cur);
    if (!fname) return 0;
    advance();
    if (!expect_kind(TK_LPAREN, "expected '('")) return 0;

    if (cur.kind != TK_RPAREN) {
        for (;;) {
            char *pn;
            if (failed()) return 0;
            if (cur.kind == TK_STAR || cur.kind == TK_DSTAR) {
                set_err(cur.line, "unsupported syntax");
                return 0;
            }
            if (cur.kind != TK_NAME) {
                set_err(cur.line, "expected name");
                return 0;
            }
            if (count >= MP_PARSE_MAX_NAMES) {
                set_err(cur.line, "too many names");
                return 0;
            }
            pn = dup_tok(&cur);
            if (!pn) return 0;
            tmp_names[count++] = pn;
            advance();
            if (failed()) return 0;
            if (cur.kind == TK_ASSIGN) {
                MpNode *de;
                advance();
                de = parse_expr();
                if (!de) return 0;
                link_node(&defhead, &deftail, de);
                ndefs++;
            } else if (ndefs > 0u) {
                set_err(cur.line, "non-default argument follows default argument");
                return 0;
            }
            if (cur.kind == TK_COMMA) {
                advance();
                if (cur.kind == TK_RPAREN) break;
                continue;
            }
            break;
        }
    }
    if (!expect_kind(TK_RPAREN, "expected ')'")) return 0;

    n = mk_node(N_DEF, 0, 0, 0, line);
    if (!n) return 0;
    n->name = fname;
    n->nnames = count;
    n->defaults = defhead;
    if (count > 0) {
        n->names = alloc_names(count);
        if (!n->names) return 0;
        for (i = 0; i < count; i++) n->names[i] = tmp_names[i];
    }

    if (!expect_kind(TK_COLON, "expected ':'")) return 0;
    body = parse_suite();
    if (!body) return 0;
    n->b = body;
    return n;
}

static MpNode *parse_try(void)
{
    uint16_t line = cur.line;
    MpNode *body;
    MpNode *root;
    MpNode *hhead = 0;
    MpNode *htail = 0;
    MpNode *elsebody = 0;
    MpNode *finbody = 0;
    int saw_catchall = 0;

    advance(); /* 'try' */
    if (!expect_kind(TK_COLON, "expected ':'")) return 0;
    body = parse_suite();
    if (!body) return 0;

    while (!failed() && cur.kind == TK_EXCEPT) {
        uint16_t hline = cur.line;
        MpNode *etype = 0;
        char *bind = 0;
        MpNode *hbody;
        MpNode *h;

        advance(); /* 'except' */
        if (saw_catchall) {
            set_err(hline, msg_except_last);
            return 0;
        }
        if (cur.kind == TK_COLON) {
            saw_catchall = 1;
        } else {
            etype = parse_expr();
            if (!etype) return 0;
            if (cur.kind == TK_AS) {
                advance();
                if (cur.kind != TK_NAME) {
                    set_err(cur.line, "expected name");
                    return 0;
                }
                bind = dup_tok(&cur);
                if (!bind) return 0;
                advance();
            }
        }
        if (!expect_kind(TK_COLON, "expected ':'")) return 0;
        hbody = parse_suite();
        if (!hbody) return 0;
        h = node_new(N_EXCEPT, hline);
        if (!h) return 0;
        h->a = etype;
        h->b = hbody;
        h->name = bind;
        link_node(&hhead, &htail, h);
    }

    if (!failed() && cur.kind == TK_ELSE) {
        if (hhead == 0) {
            set_err(cur.line, "'else' requires 'except'");
            return 0;
        }
        advance();
        if (!expect_kind(TK_COLON, "expected ':'")) return 0;
        elsebody = parse_suite();
        if (!elsebody) return 0;
    }
    if (!failed() && cur.kind == TK_FINALLY) {
        advance();
        if (!expect_kind(TK_COLON, "expected ':'")) return 0;
        finbody = parse_suite();
        if (!finbody) return 0;
    }
    if (!failed() && hhead == 0 && finbody == 0) {
        set_err(line, msg_except_or_finally);
        return 0;
    }
    root = node_new(N_TRY, line);
    if (!root) return 0;
    root->a = body;
    root->b = hhead;
    root->c = elsebody;
    root->d = finbody;
    return root;
}

static MpNode *parse_with(void)
{
    uint16_t line = cur.line;
    MpNode *ctx;
    MpNode *body;
    MpNode *n;
    char *bind = 0;

    advance(); /* 'with' */
    ctx = parse_expr();
    if (!ctx) return 0;
    if (cur.kind == TK_AS) {
        advance();
        if (cur.kind != TK_NAME) {
            set_err(cur.line, "expected name");
            return 0;
        }
        bind = dup_tok(&cur);
        if (!bind) return 0;
        advance();
    }
    if (!expect_kind(TK_COLON, "expected ':'")) return 0;
    body = parse_suite();
    if (!body) return 0;
    n = node_new(N_WITH, line);
    if (!n) return 0;
    n->a = ctx;
    n->b = body;
    n->name = bind;
    return n;
}

static MpNode *parse_statement(void)
{
    MpNode *r;
    if (stmt_depth >= MP_PARSE_MAX_DEPTH) {
        set_err(cur.line, "too deeply nested");
        return 0;
    }
    stmt_depth++;
    if (cur.kind == TK_INDENT) {
        set_err(cur.line, msg_unexpected_indent);
        r = 0;
    } else if (cur.kind == TK_IF) r = parse_if();
    else if (cur.kind == TK_WHILE) r = parse_while();
    else if (cur.kind == TK_FOR) r = parse_for();
    else if (cur.kind == TK_DEF) r = parse_def();
    else if (cur.kind == TK_TRY) r = parse_try();
    else if (cur.kind == TK_WITH) r = parse_with();
    else r = parse_simple_stmt_line();
    stmt_depth--;
    return r;
}

/* ------------------------------------------------------------------------- */
/* Public entry point                                                        */
/* ------------------------------------------------------------------------- */
struct MpNode *mp_parse(const char *src)
{
    MpNode *head;

    mp_parse_error[0] = 0;
    mp_parse_errline = 0;
    pending_atom = 0;
    expr_depth = 0;
    stmt_depth = 0;

    if (!src) {
        set_err(1, msg_invalid_syntax);
        return 0;
    }

    mp_lex_init(src);
    advance();
    if (failed()) return 0;

    head = parse_stmt_list();
    if (failed()) return 0;
    if (cur.kind != TK_EOF) {
        set_err(cur.line, msg_invalid_syntax);
        return 0;
    }
    return head;
}
