/*
 * Compact built-in functions, object methods and module lookup for the
 * STC32G144K MicroPython-compatible runtime.
 *
 * Constraints: no stdio/malloc, no 64-bit, no VLA, 16-bit int / 32-bit long.
 */
#include "mpy.h"
#include "mp_hal.h"
#include "mp_obj_internal.h"
#include "mp_ast.h"
#if MP_ENABLE_VFS
#include "mp_vfs.h"
#endif

#define ARG_ANY 0xFFFFu

/* ------------------------------------------------------------------------- */
/* Small helpers                                                             */
/* ------------------------------------------------------------------------- */
static int streq(const char *a, const char *b)
{
    if (!a || !b) return 0;
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static int mem_eq(const char *a, const char *b, uint16_t n)
{
    uint16_t i;
    for (i = 0; i < n; i++) {
        if (a[i] != b[i]) return 0;
    }
    return 1;
}

static int is_ws(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' ||
           c == '\v' || c == '\f';
}

static int is_digit_c(char c)
{
    return c >= '0' && c <= '9';
}

static int is_alpha_c(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static void oom(void)
{
    if (!mp_error) mp_error_set(msg_out_of_memory);
}

static int nargs(const MpCall *c, uint16_t lo, uint16_t hi)
{
    if (c->nargs < lo) {
        mp_error_set(msg_not_enough_arguments);
        return 0;
    }
    if (hi != ARG_ANY && c->nargs > hi) {
        mp_error_set(msg_too_many_arguments);
        return 0;
    }
    return 1;
}

static int need_int(MpValue v, mp_int_t *out)
{
    if (v.type == MP_INT || v.type == MP_BOOL) {
        *out = v.u.i;
        return 1;
    }
    mp_error_set("expected int");
    return 0;
}

static int kw_reverse(const MpCall *c, int *rev)
{
    uint16_t i;
    *rev = 0;
    if (!c->kwnames) return 1;
    for (i = 0; i < c->nkw; i++) {
        if (streq(c->kwnames[i], "reverse")) {
            *rev = mp_truthy(c->kwvals[i]) ? 1 : 0;
        } else {
            mp_error_set(msg_unexpected_keyword_argument);
            return 0;
        }
    }
    return 1;
}

static void *self_obj(const MpCall *c, uint8_t type)
{
    if (c->self.type != type || !c->self.u.p) {
        mp_error_set(msg_invalid_self);
        return NULL;
    }
    return c->self.u.p;
}

static int iter_len(MpValue v, mp_int_t *n)
{
    *n = mp_seq_len(v);
    if (*n < 0) {
        mp_error_set(msg_object_is_not_iterable);
        return 0;
    }
    return 1;
}

static int append_val(MpValue lst, MpValue item)
{
    if (mp_list_append(lst, item) != 0) {
        oom();
        return 0;
    }
    return 1;
}

static int append_str(MpValue lst, const char *p, uint16_t n)
{
    MpValue sv = mp_str_new(p, n);
    if (sv.type != MP_STR) return 0;
    if (mp_list_append(lst, sv) != 0) {
        mp_release(sv);
        oom();
        return 0;
    }
    mp_release(sv);
    return 1;
}

static int str_arg(MpValue v, const char **p, uint16_t *n)
{
    MpStr *s;
    if (v.type != MP_STR || !v.u.p) return 0;
    s = (MpStr *)v.u.p;
    *p = s->buf;
    *n = s->len;
    return 1;
}

static MpValue one_char_str(char c)
{
    return mp_str_new(&c, 1u);
}

/* Encoding names: 1 = UTF-8, 2 = ASCII, 0 = unknown. */
static int enc_kind(const char *p, uint16_t n)
{
    char norm[10];
    uint16_t i, k = 0;
    if (p == NULL) return 0;
    for (i = 0; i < n && k < 9u; i++) {
        char c = p[i];
        if (c == '-' || c == '_' || c == ' ') continue;
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        norm[k++] = c;
    }
    norm[k] = '\0';
    if (k == 4u && norm[0] == 'u' && norm[1] == 't' &&
        norm[2] == 'f' && norm[3] == '8') {
        return 1;
    }
    if (k == 5u && norm[0] == 'a' && norm[1] == 's' &&
        norm[2] == 'c' && norm[3] == 'i' && norm[4] == 'i') {
        return 2;
    }
    return 0;
}

/* Strict UTF-8 validation (rejects overlongs, surrogates and >U+10FFFF). */
int mp_utf8_valid(const uint8_t *p, uint16_t len)
{
    uint32_t i = 0;
    uint32_t n = (uint32_t)len;
    while (i < n) {
        uint8_t c = p[i];
        if (c < 0x80u) {
            i++;
        } else if (c >= 0xC2u && c <= 0xDFu) {
            if (i + 1u >= n || (p[i + 1u] & 0xC0u) != 0x80u) return 0;
            i += 2u;
        } else if (c == 0xE0u) {
            if (i + 2u >= n || p[i + 1u] < 0xA0u || p[i + 1u] > 0xBFu ||
                (p[i + 2u] & 0xC0u) != 0x80u) return 0;
            i += 3u;
        } else if ((c >= 0xE1u && c <= 0xECu) || c == 0xEEu || c == 0xEFu) {
            if (i + 2u >= n || (p[i + 1u] & 0xC0u) != 0x80u ||
                (p[i + 2u] & 0xC0u) != 0x80u) return 0;
            i += 3u;
        } else if (c == 0xEDu) {
            if (i + 2u >= n || p[i + 1u] < 0x80u || p[i + 1u] > 0x9Fu ||
                (p[i + 2u] & 0xC0u) != 0x80u) return 0;
            i += 3u;
        } else if (c == 0xF0u) {
            if (i + 3u >= n || p[i + 1u] < 0x90u || p[i + 1u] > 0xBFu ||
                (p[i + 2u] & 0xC0u) != 0x80u ||
                (p[i + 3u] & 0xC0u) != 0x80u) return 0;
            i += 4u;
        } else if (c >= 0xF1u && c <= 0xF3u) {
            if (i + 3u >= n || (p[i + 1u] & 0xC0u) != 0x80u ||
                (p[i + 2u] & 0xC0u) != 0x80u ||
                (p[i + 3u] & 0xC0u) != 0x80u) return 0;
            i += 4u;
        } else if (c == 0xF4u) {
            if (i + 3u >= n || p[i + 1u] < 0x80u || p[i + 1u] > 0x8Fu ||
                (p[i + 2u] & 0xC0u) != 0x80u ||
                (p[i + 3u] & 0xC0u) != 0x80u) return 0;
            i += 4u;
        } else {
            return 0;
        }
    }
    return 1;
}

/* ------------------------------------------------------------------------- */
/* Builtin functions                                                         */
/* ------------------------------------------------------------------------- */
static MpValue bi_print(const MpCall *call)
{
    const char *sep = " ";
    const char *end = "\n";
    uint16_t sl = 1, el = 1, i;
    MpValue sv;
    MpStr *sp;

    for (i = 0; i < call->nkw; i++) {
        if (streq(call->kwnames[i], "sep")) {
            if (call->kwvals[i].type != MP_STR) {
                mp_error_set(msg_sep_must_be_str);
                return mp_none();
            }
            sp = (MpStr *)call->kwvals[i].u.p;
            sep = sp->buf;
            sl = sp->len;
        } else if (streq(call->kwnames[i], "end")) {
            if (call->kwvals[i].type != MP_STR) {
                mp_error_set(msg_end_must_be_str);
                return mp_none();
            }
            sp = (MpStr *)call->kwvals[i].u.p;
            end = sp->buf;
            el = sp->len;
        } else {
            mp_error_set(msg_unexpected_keyword_argument);
            return mp_none();
        }
    }
    for (i = 0; i < call->nargs; i++) {
        sv = mp_to_str(call->args[i]);
        if (sv.type != MP_STR) {
            if (!mp_error) mp_error_set(msg_cannot_convert_to_str);
            mp_release(sv);
            return mp_none();
        }
        sp = (MpStr *)sv.u.p;
        if (sp->len) mp_hal_write(sp->buf, sp->len);
        mp_release(sv);
        if (i + 1 < call->nargs && sl) mp_hal_write(sep, sl);
    }
    if (el) mp_hal_write(end, el);
    return mp_none();
}

static MpValue bi_len(const MpCall *call)
{
    mp_int_t n;
    if (!nargs(call, 1, 1)) return mp_none();
    n = mp_seq_len(call->args[0]);
    if (n < 0) {
        mp_error_set(msg_object_has_no_len);
        return mp_none();
    }
    return mp_int(n);
}

static MpValue bi_range(const MpCall *call)
{
    mp_int_t a = 0, b = 0, s = 1;
    if (!nargs(call, 1, 3)) return mp_none();
    if (!need_int(call->args[0], &a)) return mp_none();
    if (call->nargs == 1) {
        b = a;
        a = 0;
    } else {
        if (!need_int(call->args[1], &b)) return mp_none();
        if (call->nargs == 3 && !need_int(call->args[2], &s)) return mp_none();
    }
    if (s == 0) {
        mp_error_set(msg_range_step_zero);
        return mp_none();
    }
    return mp_range_new(a, b, s);
}

static MpValue bi_abs(const MpCall *call)
{
    MpValue v;
    if (!nargs(call, 1, 1)) return mp_none();
    v = call->args[0];
    if (v.type == MP_INT || v.type == MP_BOOL) {
        mp_int_t i = v.u.i;
        if (i < 0) i = -i;
        return mp_int(i);
    }
    if (v.type == MP_FLOAT) {
        float f = v.u.f;
        if (f < 0.0f) f = -f;
        return mp_float(f);
    }
    mp_error_set("bad operand type for abs()");
    return mp_none();
}

static int digit_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'z') return c - 'a' + 10;
    if (c >= 'A' && c <= 'Z') return c - 'A' + 10;
    return -1;
}

/* int(str, base) parser: base 0 auto-detects 0x/0b/0o. */
static int parse_int_base(const char *p, uint16_t len, int base, mp_int_t *out)
{
    uint16_t i = 0;
    uint8_t neg = 0;
    uint32_t acc = 0;
    int any = 0;

    while (i < len && is_ws(p[i])) i++;
    if (i < len && (p[i] == '+' || p[i] == '-')) {
        neg = (p[i] == '-');
        i++;
    }
    if (base == 0) {
        base = 10;
        if (i + 1 < len && p[i] == '0') {
            char c = p[i + 1];
            if (c == 'x' || c == 'X') { base = 16; i += 2; }
            else if (c == 'b' || c == 'B') { base = 2; i += 2; }
            else if (c == 'o' || c == 'O') { base = 8; i += 2; }
        }
    } else if (base == 16 && i + 1 < len && p[i] == '0' &&
               (p[i + 1] == 'x' || p[i + 1] == 'X')) {
        i += 2;
    } else if (base == 2 && i + 1 < len && p[i] == '0' &&
               (p[i + 1] == 'b' || p[i + 1] == 'B')) {
        i += 2;
    } else if (base == 8 && i + 1 < len && p[i] == '0' &&
               (p[i + 1] == 'o' || p[i + 1] == 'O')) {
        i += 2;
    }
    if (base < 2 || base > 36) return 0;
    while (i < len) {
        int d;
        if (is_ws(p[i])) {
            while (i < len && is_ws(p[i])) i++;
            break;
        }
        d = digit_val(p[i]);
        if (d < 0 || d >= base) return 0;
        any = 1;
        acc = acc * (uint32_t)base + (uint32_t)d;
        i++;
    }
    if (!any || i != len) return 0;
    *out = neg ? (mp_int_t)(0u - acc) : (mp_int_t)acc;
    return 1;
}

static MpValue bi_int(const MpCall *call)
{
    mp_int_t r;
    int base = 10;
    const char *sp;
    uint16_t sl;

    if (!nargs(call, 0, 2)) return mp_none();
    if (call->nargs == 0) return mp_int(0);
    if (call->nargs == 2) {
        if (!need_int(call->args[1], &r)) return mp_none();
        base = (int)r;
        if (base != 0 && (base < 2 || base > 36)) {
            mp_error_set("int() base must be >= 2 and <= 36, or 0");
            return mp_none();
        }
        if (!str_arg(call->args[0], &sp, &sl)) {
            mp_error_set("int() can't convert non-string with explicit base");
            return mp_none();
        }
        if (!parse_int_base(sp, sl, base, &r)) {
            mp_error_set(msg_invalid_int);
            return mp_none();
        }
        return mp_int(r);
    }
    if (!mp_to_int(call->args[0], &r)) return mp_none();
    return mp_int(r);
}

static MpValue bi_float(const MpCall *call)
{
    float f;
    if (!nargs(call, 0, 1)) return mp_none();
    if (call->nargs == 0) return mp_float(0.0f);
    if (!mp_to_float(call->args[0], &f)) return mp_none();
    return mp_float(f);
}

static MpValue bi_str(const MpCall *call)
{
    if (!nargs(call, 0, 1)) return mp_none();
    if (call->nargs == 0) return mp_str_new("", 0);
    return mp_to_str(call->args[0]);
}

static MpValue bi_bytes(const MpCall *call)
{
    MpValue arg, r;
    MpStr *s;
    const char *enc;
    uint16_t enclen, i;
    mp_int_t n;
    int kind;

    if (!nargs(call, 0, 2)) return mp_none();
    if (call->nargs == 0) return mp_bytes_new(NULL, 0);
    arg = call->args[0];

    if (call->nargs == 2) {
        if (arg.type != MP_STR || !arg.u.p) {
            mp_error_set("bytes() expects str with encoding");
            return mp_none();
        }
        if (!str_arg(call->args[1], &enc, &enclen)) {
            mp_error_set("encoding must be str");
            return mp_none();
        }
        kind = enc_kind(enc, enclen);
        if (kind == 0) {
            mp_error_set("unknown encoding");
            return mp_none();
        }
        s = (MpStr *)arg.u.p;
        if (kind == 2) {
            for (i = 0; i < s->len; i++) {
                if ((uint8_t)s->buf[i] >= 0x80u) {
                    mp_exc_set(MP_EXC_VALUE_ERROR, 0, "ascii encode error");
                    return mp_none();
                }
            }
        }
        return mp_bytes_new(s->buf, s->len);
    }

    if (arg.type == MP_BYTES) {
        if (!arg.u.p) return mp_bytes_new(NULL, 0);
        s = (MpStr *)arg.u.p;
        return mp_bytes_new(s->buf, s->len);
    }
    if (arg.type == MP_STR) {
        if (!arg.u.p) return mp_bytes_new(NULL, 0);
        s = (MpStr *)arg.u.p;
        return mp_bytes_new(s->buf, s->len);
    }
    if (arg.type == MP_INT || arg.type == MP_BOOL) {
        n = arg.u.i;
        if (n < 0) {
            mp_exc_set(MP_EXC_VALUE_ERROR, 0, "negative count");
            return mp_none();
        }
        if (n > 65535) {
            mp_error_set("bytes too large");
            return mp_none();
        }
        r = mp_bytes_new(NULL, (uint16_t)n);
        if (r.type != MP_BYTES) {
            if (!mp_error) mp_error_set(msg_out_of_memory);
            return mp_none();
        }
        s = (MpStr *)r.u.p;
        for (i = 0; i < (uint16_t)n; i++) s->buf[i] = '\0';
        return r;
    }

    n = mp_seq_len(arg);
    if (n < 0) {
        mp_error_set(msg_object_is_not_iterable);
        return mp_none();
    }
    if (n > 65535) {
        mp_error_set("bytes too large");
        return mp_none();
    }
    r = mp_bytes_new(NULL, (uint16_t)n);
    if (r.type != MP_BYTES) {
        if (!mp_error) mp_error_set(msg_out_of_memory);
        return mp_none();
    }
    s = (MpStr *)r.u.p;
    for (i = 0; i < (uint16_t)n; i++) {
        MpValue it;
        mp_int_t bv;
        if (!mp_seq_get(arg, (mp_int_t)i, &it)) {
            mp_release(r);
            mp_error_set("iteration failed");
            return mp_none();
        }
        if (it.type != MP_INT && it.type != MP_BOOL) {
            mp_release(it);
            mp_release(r);
            mp_exc_set(MP_EXC_TYPE_ERROR, 0, "bytes() argument must be an int");
            return mp_none();
        }
        bv = it.u.i;
        mp_release(it);
        if (bv < 0 || bv > 255) {
            mp_release(r);
            mp_exc_set(MP_EXC_VALUE_ERROR, 0, "bytes must be in range(0, 256)");
            return mp_none();
        }
        s->buf[i] = (char)(uint8_t)bv;
    }
    return r;
}

static MpValue bi_repr(const MpCall *call)
{
    if (!nargs(call, 1, 1)) return mp_none();
    return mp_to_repr(call->args[0]);
}

static MpValue bi_bool(const MpCall *call)
{
    if (!nargs(call, 0, 1)) return mp_none();
    if (call->nargs == 0) return mp_bool(0);
    return mp_bool(mp_truthy(call->args[0]));
}

static MpValue bi_type(const MpCall *call)
{
    const char *tn;
    if (!nargs(call, 1, 1)) return mp_none();
    tn = mp_type_name_value(call->args[0]);
    if (!tn) tn = "object";
    return mp_str_cstr(tn);
}

#if MP_ENABLE_EVAL_EXEC
static MpValue bi_eval(const MpCall *call) MP_REENTRANT
{
    const char *sp;
    uint16_t sl;
    if (!nargs(call, 1, 1)) return mp_none();
    if (!str_arg(call->args[0], &sp, &sl)) {
        mp_error_set("eval() arg must be str");
        return mp_none();
    }
    (void)sl;
    return mp_eval_source(sp);
}

static MpValue bi_exec(const MpCall *call) MP_REENTRANT
{
    const char *sp;
    uint16_t sl;
    if (!nargs(call, 1, 1)) return mp_none();
    if (!str_arg(call->args[0], &sp, &sl)) {
        mp_error_set("exec() arg must be str");
        return mp_none();
    }
    (void)sl;
    if (mp_exec_source(sp) != 0) return mp_none();
    return mp_none();
}
#endif /* MP_ENABLE_EVAL_EXEC */

/* Snapshot the length before appending so a.extend(a) terminates. */
static int extend_seq(MpValue dst, MpValue seq, int reverse)
{
    mp_int_t n, i;
    if (!iter_len(seq, &n)) return 0;
    for (i = 0; i < n; i++) {
        MpValue item;
        int ok;
        if (!mp_seq_get(seq, reverse ? n - 1 - i : i, &item)) return 0;
        ok = append_val(dst, item);
        mp_release(item);
        if (!ok) return 0;
    }
    return 1;
}

static MpValue copy_list(MpValue seq, int reverse)
{
    MpValue lst = mp_list_new(0);
    if (lst.type == MP_LIST && !extend_seq(lst, seq, reverse)) {
        mp_release(lst);
        return mp_none();
    }
    return lst;
}

static MpValue bi_list(const MpCall *call)
{
    if (!nargs(call, 0, 1)) return mp_none();
    if (call->nargs == 0) return mp_list_new(0);
    return copy_list(call->args[0], 0);
}

static MpValue bi_tuple(const MpCall *call)
{
    MpValue tv, item;
    MpTuple *tp;
    mp_int_t n, i;

    if (!nargs(call, 0, 1)) return mp_none();
    if (call->nargs == 0) return mp_tuple_new(0);
    if (!iter_len(call->args[0], &n)) return mp_none();
    if (n > 65535) {
        mp_error_set("too many items");
        return mp_none();
    }
    tv = mp_tuple_new((uint16_t)n);
    if (tv.type != MP_TUPLE) return mp_none();
    tp = (MpTuple *)tv.u.p;
    for (i = 0; i < n; i++) {
        if (!mp_seq_get(call->args[0], i, &item)) {
            mp_release(tv);
            mp_error_set("iteration failed");
            return mp_none();
        }
        tp->items[i] = item;
    }
    return tv;
}

static MpValue bi_dict(const MpCall *call)
{
    MpValue res;
    uint16_t kw;
    if (!nargs(call, 0, 1)) return mp_none();
    res = mp_dict_new();
    if (res.type != MP_DICT) return mp_none();
    for (kw = 0; kw < call->nkw; kw++) {
        MpValue ks = mp_str_cstr(call->kwnames[kw]);
        if (ks.type != MP_STR) {
            oom();
            mp_release(res);
            return mp_none();
        }
        if (mp_dict_set(res, ks, call->kwvals[kw]) != 0) {
            mp_release(ks);
            mp_release(res);
            return mp_none();
        }
        mp_release(ks);
    }
    if (call->nargs == 1) {
        MpValue src = call->args[0];
        if (src.type == MP_DICT && src.u.p) {
            MpDict *d = (MpDict *)src.u.p;
            MpDictEnt *es = (MpDictEnt *)d->ents;
            uint16_t i;
            for (i = 0; i < d->len; i++) {
                if (mp_dict_set(res, es[i].key, es[i].val) != 0) {
                    mp_release(res);
                    return mp_none();
                }
            }
        } else if (src.type == MP_LIST || src.type == MP_TUPLE) {
            mp_int_t n = mp_seq_len(src), i;
            for (i = 0; i < n; i++) {
                MpValue pair, k, v;
                if (!mp_seq_get(src, i, &pair)) {
                    mp_release(res);
                    mp_error_set(msg_invalid_dict_item);
                    return mp_none();
                }
                if (mp_seq_len(pair) != 2 ||
                    !mp_seq_get(pair, 0, &k) || !mp_seq_get(pair, 1, &v)) {
                    mp_release(pair);
                    mp_release(res);
                    mp_error_set(msg_invalid_dict_item);
                    return mp_none();
                }
                mp_release(pair);
                if (mp_dict_set(res, k, v) != 0) {
                    mp_release(k);
                    mp_release(v);
                    mp_release(res);
                    return mp_none();
                }
                mp_release(k);
                mp_release(v);
            }
        } else {
            mp_release(res);
            mp_error_set("dict() expects a mapping or sequence");
            return mp_none();
        }
    }
    return res;
}

static MpValue bi_minmax(const MpCall *call, int want_max)
{
    uint8_t op = want_max ? OP_GT : OP_LT;
    uint16_t i;
    MpValue best;

    if (call->nargs == 0) {
        mp_error_set("expected at least 1 argument");
        return mp_none();
    }
    if (call->nargs == 1) {
        mp_int_t n = mp_seq_len(call->args[0]);
        mp_int_t k;
        if (n < 0) {
            mp_error_set(msg_object_is_not_iterable);
            return mp_none();
        }
        if (n == 0) {
            mp_error_set(msg_arg_is_an_empty_sequence);
            return mp_none();
        }
        if (!mp_seq_get(call->args[0], 0, &best)) {
            mp_error_set("iteration failed");
            return mp_none();
        }
        for (k = 1; k < n; k++) {
            MpValue item;
            int r = 0;
            if (!mp_seq_get(call->args[0], k, &item)) {
                mp_release(best);
                mp_error_set("iteration failed");
                return mp_none();
            }
            if (!mp_compare(item, best, op, &r)) {
                mp_release(item);
                mp_release(best);
                return mp_none();
            }
            if (r) {
                mp_release(best);
                best = item;
            } else {
                mp_release(item);
            }
        }
        return best;
    }
    best = mp_retain(call->args[0]);
    for (i = 1; i < call->nargs; i++) {
        int r = 0;
        if (!mp_compare(call->args[i], best, op, &r)) {
            mp_release(best);
            return mp_none();
        }
        if (r) {
            mp_release(best);
            best = mp_retain(call->args[i]);
        }
    }
    return best;
}

static MpValue bi_min(const MpCall *call) { return bi_minmax(call, 0); }
static MpValue bi_max(const MpCall *call) { return bi_minmax(call, 1); }

static MpValue bi_sum(const MpCall *call)
{
    mp_int_t n, i;
    int use_float = 0;
    mp_int_t isum = 0;
    float fsum = 0.0f;

    if (!nargs(call, 1, 2)) return mp_none();
    if (call->nargs == 2) {
        if (call->args[1].type == MP_FLOAT) {
            use_float = 1;
            fsum = call->args[1].u.f;
        } else if (!mp_to_int(call->args[1], &isum)) {
            return mp_none();
        }
    }
    if (!iter_len(call->args[0], &n)) return mp_none();
    for (i = 0; i < n; i++) {
        MpValue it;
        if (!mp_seq_get(call->args[0], i, &it)) {
            mp_error_set("iteration failed");
            return mp_none();
        }
        if (use_float || it.type == MP_FLOAT) {
            if (!use_float) {
                fsum = (float)isum;
                use_float = 1;
            }
            if (it.type == MP_FLOAT) fsum += it.u.f;
            else if (it.type == MP_INT || it.type == MP_BOOL) fsum += (float)it.u.i;
            else {
                mp_release(it);
                mp_error_set(msg_unsupported_type_for_sum);
                return mp_none();
            }
        } else if (it.type == MP_INT || it.type == MP_BOOL) {
            isum += it.u.i;
        } else {
            mp_release(it);
            mp_error_set(msg_unsupported_type_for_sum);
            return mp_none();
        }
        mp_release(it);
    }
    return use_float ? mp_float(fsum) : mp_int(isum);
}

static MpValue bi_any(const MpCall *call)
{
    mp_int_t n, i;
    if (!nargs(call, 1, 1)) return mp_none();
    if (!iter_len(call->args[0], &n)) return mp_none();
    for (i = 0; i < n; i++) {
        MpValue it;
        int t;
        if (!mp_seq_get(call->args[0], i, &it)) break;
        t = mp_truthy(it);
        mp_release(it);
        if (t) return mp_bool(1);
    }
    return mp_bool(0);
}

static MpValue bi_all(const MpCall *call)
{
    mp_int_t n, i;
    if (!nargs(call, 1, 1)) return mp_none();
    if (!iter_len(call->args[0], &n)) return mp_none();
    for (i = 0; i < n; i++) {
        MpValue it;
        int t;
        if (!mp_seq_get(call->args[0], i, &it)) break;
        t = mp_truthy(it);
        mp_release(it);
        if (!t) return mp_bool(0);
    }
    return mp_bool(1);
}

static MpValue bi_round(const MpCall *call)
{
    float x;
    if (!nargs(call, 1, 2)) return mp_none();
    if (call->args[0].type == MP_INT || call->args[0].type == MP_BOOL) {
        return mp_int(call->args[0].u.i);
    }
    if (call->args[0].type != MP_FLOAT) {
        mp_error_set(msg_round_type);
        return mp_none();
    }
    x = call->args[0].u.f;
    if (call->nargs == 1) {
        mp_int_t r = (mp_int_t)(x + (x >= 0.0f ? 0.5f : -0.5f));
        return mp_int(r);
    }
    {
        mp_int_t nd;
        int i;
        float scale = 1.0f, r;
        if (!need_int(call->args[1], &nd)) return mp_none();
        if (nd > 6) nd = 6;
        if (nd >= 0) {
            for (i = 0; i < nd; i++) scale *= 10.0f;
            r = x * scale;
            r = (float)(mp_int_t)(r + (r >= 0.0f ? 0.5f : -0.5f));
            return mp_float(r / scale);
        }
        for (i = 0; i < -nd && i < 9; i++) scale *= 10.0f;
        r = x / scale;
        r = (float)(mp_int_t)(r + (r >= 0.0f ? 0.5f : -0.5f));
        return mp_float(r * scale);
    }
}

static MpValue bi_chr(const MpCall *call)
{
    mp_int_t i;
    char c;
    if (!nargs(call, 1, 1)) return mp_none();
    if (!need_int(call->args[0], &i)) return mp_none();
    if (i < 0 || i > 255) {
        mp_error_set(msg_chr_range);
        return mp_none();
    }
    c = (char)i;
    return one_char_str(c);
}

static MpValue bi_ord(const MpCall *call)
{
    const char *p;
    uint16_t n;
    if (!nargs(call, 1, 1)) return mp_none();
    if (!str_arg(call->args[0], &p, &n) || n != 1u) {
        mp_error_set("ord() expects a character");
        return mp_none();
    }
    return mp_int((mp_int_t)(uint8_t)p[0]);
}

static MpValue fmt_int_base(const MpCall *call, uint8_t base, const char *prefix)
{
    mp_int_t v, i;
    uint32_t u;
    char digits[36];
    char out[40];
    uint16_t n = 0, k = 0, plen = 0;
    const char *tab = "0123456789abcdef";
    int neg = 0;

    if (!nargs(call, 1, 1)) return mp_none();
    if (!need_int(call->args[0], &v)) return mp_none();
    if (v < 0) {
        neg = 1;
        u = 0u - (uint32_t)v;
    } else {
        u = (uint32_t)v;
    }
    do {
        digits[n++] = tab[u % base];
        u /= base;
    } while (u != 0u);
    if (neg) out[k++] = '-';
    while (prefix[plen]) {
        out[k++] = prefix[plen++];
    }
    for (i = (mp_int_t)n - 1; i >= 0; i--) {
        out[k++] = digits[i];
    }
    return mp_str_new(out, k);
}

static MpValue bi_hex(const MpCall *call) { return fmt_int_base(call, 16u, "0x"); }
static MpValue bi_bin(const MpCall *call) { return fmt_int_base(call, 2u, "0b"); }
static MpValue bi_oct(const MpCall *call) { return fmt_int_base(call, 8u, "0o"); }

static int sort_list(MpList *l, int rev)
{
    uint16_t i, j;
    for (i = 1; i < l->len; i++) {
        MpValue key = l->items[i];
        j = i;
        while (j > 0) {
            int move;
            if (!mp_compare(key, l->items[j - 1], rev ? OP_GT : OP_LT, &move)) {
                /* Restore ownership if a comparison fails after shifting. */
                l->items[j] = key;
                return 0;
            }
            if (!move) break;
            l->items[j] = l->items[j - 1];
            j--;
        }
        l->items[j] = key;
    }
    return 1;
}

static MpValue bi_sorted(const MpCall *call)
{
    MpValue lst;
    int rev = 0;
    if (!nargs(call, 1, 1) || !kw_reverse(call, &rev)) return mp_none();
    lst = copy_list(call->args[0], 0);
    if (lst.type == MP_LIST && !sort_list((MpList *)lst.u.p, rev)) {
        mp_release(lst);
        return mp_none();
    }
    return lst;
}

static MpValue bi_reversed(const MpCall *call)
{
    if (!nargs(call, 1, 1)) return mp_none();
    return copy_list(call->args[0], 1);
}

static MpValue bi_enumerate(const MpCall *call)
{
    mp_int_t n, i, start = 0;
    MpValue lst;
    if (!nargs(call, 1, 2)) return mp_none();
    if (!iter_len(call->args[0], &n)) return mp_none();
    if (call->nargs == 2 && !need_int(call->args[1], &start)) return mp_none();
    lst = mp_list_new(0);
    if (lst.type != MP_LIST) return mp_none();
    for (i = 0; i < n; i++) {
        MpValue item, tv;
        MpTuple *tp;
        if (!mp_seq_get(call->args[0], i, &item)) break;
        tv = mp_tuple_new(2u);
        if (tv.type != MP_TUPLE) {
            mp_release(item);
            mp_release(lst);
            return mp_none();
        }
        tp = (MpTuple *)tv.u.p;
        tp->items[0] = mp_int(start + i);
        tp->items[1] = item;
        if (!append_val(lst, tv)) {
            mp_release(tv);
            mp_release(lst);
            return mp_none();
        }
        mp_release(tv);
    }
    return lst;
}

static MpValue bi_zip(const MpCall *call)
{
    mp_int_t n = 0x7FFFFFFFL, i;
    uint16_t a;
    MpValue lst;
    if (call->nargs == 0) return mp_list_new(0);
    for (a = 0; a < call->nargs; a++) {
        mp_int_t na = mp_seq_len(call->args[a]);
        if (na < 0) {
            mp_error_set(msg_object_is_not_iterable);
            return mp_none();
        }
        if (na < n) n = na;
    }
    lst = mp_list_new(0);
    if (lst.type != MP_LIST) return mp_none();
    for (i = 0; i < n; i++) {
        MpValue tv = mp_tuple_new(call->nargs);
        MpTuple *tp;
        uint16_t k;
        if (tv.type != MP_TUPLE) {
            mp_release(lst);
            return mp_none();
        }
        tp = (MpTuple *)tv.u.p;
        for (k = 0; k < call->nargs; k++) {
            MpValue item;
            if (!mp_seq_get(call->args[k], i, &item)) {
                mp_release(tv);
                mp_release(lst);
                mp_error_set("iteration failed");
                return mp_none();
            }
            tp->items[k] = item;
        }
        if (!append_val(lst, tv)) {
            mp_release(tv);
            mp_release(lst);
            return mp_none();
        }
        mp_release(tv);
    }
    return lst;
}

/* ------------------------------------------------------------------------- */
/* list / tuple methods                                                      */
/* ------------------------------------------------------------------------- */
static MpValue m_list_append(const MpCall *call)
{
    if (!nargs(call, 1, 1)) return mp_none();
    if (!self_obj(call, MP_LIST)) return mp_none();
    if (!append_val(call->self, call->args[0])) return mp_none();
    return mp_none();
}

static MpValue m_list_pop(const MpCall *call)
{
    MpList *l;
    MpValue out;
    mp_int_t idx;
    uint16_t i;

    if (!nargs(call, 0, 1)) return mp_none();
    l = (MpList *)self_obj(call, MP_LIST);
    if (!l) return mp_none();
    if (l->len == 0u) {
        mp_error_set(msg_pop_from_empty_list);
        return mp_none();
    }
    idx = (mp_int_t)l->len - 1;
    if (call->nargs == 1) {
        if (!need_int(call->args[0], &idx)) return mp_none();
        if (idx < 0) idx += (mp_int_t)l->len;
        if (idx < 0 || idx >= (mp_int_t)l->len) {
            mp_error_set("pop index out of range");
            return mp_none();
        }
    }
    out = l->items[idx];
    for (i = (uint16_t)idx; i + 1u < l->len; i++) {
        l->items[i] = l->items[i + 1u];
    }
    l->len--;
    return out;
}

static MpValue m_list_clear(const MpCall *call)
{
    MpList *l;
    uint16_t i;
    if (!nargs(call, 0, 0)) return mp_none();
    l = (MpList *)self_obj(call, MP_LIST);
    if (!l) return mp_none();
    for (i = 0; i < l->len; i++) {
        mp_release(l->items[i]);
    }
    l->len = 0;
    return mp_none();
}

static MpValue m_list_insert(const MpCall *call)
{
    MpList *l;
    mp_int_t idx;
    uint16_t k, old;

    if (!nargs(call, 2, 2)) return mp_none();
    l = (MpList *)self_obj(call, MP_LIST);
    if (!l) return mp_none();
    if (!need_int(call->args[0], &idx)) return mp_none();
    old = l->len;
    if (idx < 0) idx += (mp_int_t)l->len;
    if (idx < 0) idx = 0;
    if (idx > (mp_int_t)l->len) idx = (mp_int_t)l->len;
    if (!append_val(call->self, call->args[1])) return mp_none();
    l = (MpList *)call->self.u.p;
    {
        MpValue nv = l->items[old];
        for (k = old; k > (uint16_t)idx; k--) {
            l->items[k] = l->items[k - 1u];
        }
        l->items[idx] = nv;
    }
    return mp_none();
}

static MpValue m_list_remove(const MpCall *call)
{
    MpList *l;
    uint16_t i, k;
    if (!nargs(call, 1, 1)) return mp_none();
    l = (MpList *)self_obj(call, MP_LIST);
    if (!l) return mp_none();
    for (i = 0; i < l->len; i++) {
        if (mp_equal(l->items[i], call->args[0])) {
            mp_release(l->items[i]);
            for (k = i; k + 1u < l->len; k++) {
                l->items[k] = l->items[k + 1u];
            }
            l->len--;
            return mp_none();
        }
    }
    mp_error_set("list.remove(x): x not in list");
    return mp_none();
}

static MpValue m_list_reverse(const MpCall *call)
{
    MpList *l;
    uint16_t a, b;
    if (!nargs(call, 0, 0)) return mp_none();
    l = (MpList *)self_obj(call, MP_LIST);
    if (!l) return mp_none();
    a = 0;
    b = (uint16_t)(l->len ? l->len - 1u : 0u);
    while (a < b) {
        MpValue t = l->items[a];
        l->items[a] = l->items[b];
        l->items[b] = t;
        a++;
        b--;
    }
    return mp_none();
}

static MpValue m_list_extend(const MpCall *call)
{
    if (!nargs(call, 1, 1) || !self_obj(call, MP_LIST)) return mp_none();
    extend_seq(call->self, call->args[0], 0);
    return mp_none();
}

static MpValue m_list_sort(const MpCall *call)
{
    MpList *l;
    int rev = 0;
    if (!nargs(call, 0, 0) || !kw_reverse(call, &rev)) return mp_none();
    l = (MpList *)self_obj(call, MP_LIST);
    if (l) sort_list(l, rev);
    return mp_none();
}

/* sequence index/count shared by list and tuple */
static MpValue m_seq_index(const MpCall *call)
{
    mp_int_t n, i;
    MpValue item;
    if (!nargs(call, 1, 1)) return mp_none();
    if (call->self.type != MP_LIST && call->self.type != MP_TUPLE) {
        mp_error_set(msg_invalid_self);
        return mp_none();
    }
    if (!iter_len(call->self, &n)) return mp_none();
    for (i = 0; i < n; i++) {
        if (!mp_seq_get(call->self, i, &item)) break;
        if (mp_equal(item, call->args[0])) {
            mp_release(item);
            return mp_int(i);
        }
        mp_release(item);
    }
    mp_error_set(msg_value_not_in_list);
    return mp_none();
}

static MpValue m_seq_count(const MpCall *call)
{
    mp_int_t n, i, count = 0;
    MpValue item;
    if (!nargs(call, 1, 1)) return mp_none();
    if (call->self.type != MP_LIST && call->self.type != MP_TUPLE) {
        mp_error_set(msg_invalid_self);
        return mp_none();
    }
    if (!iter_len(call->self, &n)) return mp_none();
    for (i = 0; i < n; i++) {
        if (!mp_seq_get(call->self, i, &item)) break;
        if (mp_equal(item, call->args[0])) count++;
        mp_release(item);
    }
    return mp_int(count);
}

/* ------------------------------------------------------------------------- */
/* str methods                                                               */
/* ------------------------------------------------------------------------- */
static MpStr *self_str(const MpCall *c)
{
    if (c->self.type != MP_STR || !c->self.u.p) {
        mp_error_set("invalid str");
        return NULL;
    }
    return (MpStr *)c->self.u.p;
}

static MpStr *self_bytes(const MpCall *c)
{
    if (c->self.type != MP_BYTES || !c->self.u.p) {
        mp_error_set("invalid bytes");
        return NULL;
    }
    return (MpStr *)c->self.u.p;
}

static MpValue m_str_encode(const MpCall *call)
{
    MpStr *s = self_str(call);
    const char *p;
    uint16_t n, i;
    int kind = 1;

    if (!s) return mp_none();
    if (!nargs(call, 0, 2)) return mp_none();
    if (call->nargs >= 1 && call->args[0].type != MP_NONE) {
        if (!str_arg(call->args[0], &p, &n)) {
            mp_error_set("encode() argument must be str");
            return mp_none();
        }
        kind = enc_kind(p, n);
        if (kind == 0) {
            mp_error_set("unknown encoding");
            return mp_none();
        }
    }
    if (call->nargs >= 2 && call->args[1].type != MP_NONE) {
        if (!str_arg(call->args[1], &p, &n)) {
            mp_error_set("encode() argument must be str");
            return mp_none();
        }
    }
    if (kind == 2) {
        for (i = 0; i < s->len; i++) {
            if ((uint8_t)s->buf[i] >= 0x80u) {
                mp_exc_set(MP_EXC_VALUE_ERROR, 0, "ascii encode error");
                return mp_none();
            }
        }
    }
    return mp_bytes_new(s->buf, s->len);
}

static MpValue m_bytes_decode(const MpCall *call)
{
    MpStr *s = self_bytes(call);
    const char *p;
    uint16_t n;
    int kind = 1;

    if (!s) return mp_none();
    if (!nargs(call, 0, 2)) return mp_none();
    if (call->nargs >= 1 && call->args[0].type != MP_NONE) {
        if (!str_arg(call->args[0], &p, &n)) {
            mp_error_set("decode() argument must be str");
            return mp_none();
        }
        kind = enc_kind(p, n);
        if (kind == 0) {
            mp_error_set("unknown encoding");
            return mp_none();
        }
    }
    if (call->nargs >= 2 && call->args[1].type != MP_NONE) {
        if (!str_arg(call->args[1], &p, &n)) {
            mp_error_set("decode() argument must be str");
            return mp_none();
        }
    }
    if (kind == 1) {
        if (!mp_utf8_valid((const uint8_t *)s->buf, s->len)) {
            mp_exc_set(MP_EXC_VALUE_ERROR, 0, "invalid utf-8");
            return mp_none();
        }
    } else {
        uint16_t i;
        for (i = 0; i < s->len; i++) {
            if ((uint8_t)s->buf[i] >= 0x80u) {
                mp_exc_set(MP_EXC_VALUE_ERROR, 0, "invalid ascii");
                return mp_none();
            }
        }
    }
    return mp_str_new(s->buf, s->len);
}

static MpValue m_bytes_hex(const MpCall *call)
{
    MpStr *s = self_bytes(call);
    const char *hex = "0123456789abcdef";
    MpValue r;
    MpStr *o;
    uint16_t i;

    if (!s) return mp_none();
    if (!nargs(call, 0, 0)) return mp_none();
    if (s->len > 32767u) {
        mp_error_set("string too long");
        return mp_none();
    }
    r = mp_str_alloc((uint16_t)(s->len * 2u));
    if (r.type != MP_STR) return mp_none();
    o = (MpStr *)r.u.p;
    for (i = 0; i < s->len; i++) {
        uint8_t b = (uint8_t)s->buf[i];
        o->buf[i * 2u] = hex[(b >> 4) & 0x0Fu];
        o->buf[i * 2u + 1u] = hex[b & 0x0Fu];
    }
    return r;
}

static int char_in_set(char ch, const char *set, uint16_t slen)
{
    uint16_t i;
    if (set == NULL) return is_ws(ch);
    for (i = 0; i < slen; i++) {
        if (set[i] == ch) return 1;
    }
    return 0;
}

static MpValue str_case_common(const MpCall *call, int upper)
{
    MpStr *s = self_str(call);
    char *buf;
    uint16_t i;
    MpValue r;
    if (!s) return mp_none();
    if (!nargs(call, 0, 0)) return mp_none();
    r = mp_str_alloc(s->len);
    if (r.type != MP_STR) return mp_none();
    buf = ((MpStr *)r.u.p)->buf;
    for (i = 0; i < s->len; i++) {
        char c = s->buf[i];
        if (upper) {
            if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
        } else {
            if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        }
        buf[i] = c;
    }
    return r;
}

static MpValue m_str_upper(const MpCall *call) { return str_case_common(call, 1); }
static MpValue m_str_lower(const MpCall *call) { return str_case_common(call, 0); }

static MpValue str_strip_common(const MpCall *call, int mode)
{
    MpStr *s = self_str(call);
    const char *chars = NULL;
    uint16_t clen = 0, a = 0, b;
    if (!s) return mp_none();
    if (!nargs(call, 0, 1)) return mp_none();
    if (call->nargs == 1 && call->args[0].type != MP_NONE) {
        if (!str_arg(call->args[0], &chars, &clen)) {
            mp_error_set(msg_strip_arg);
            return mp_none();
        }
    }
    b = s->len;
    if (mode & 1) {
        while (a < b && char_in_set(s->buf[a], chars, clen)) a++;
    }
    if (mode & 2) {
        while (b > a && char_in_set(s->buf[b - 1u], chars, clen)) b--;
    }
    return mp_str_new(s->buf + a, (uint16_t)(b - a));
}

static MpValue m_str_strip(const MpCall *call) { return str_strip_common(call, 3); }
static MpValue m_str_lstrip(const MpCall *call) { return str_strip_common(call, 1); }
static MpValue m_str_rstrip(const MpCall *call) { return str_strip_common(call, 2); }

static mp_int_t str_find_core(const MpStr *s, const MpStr *sub,
                              mp_int_t start, mp_int_t end, int rev)
{
    mp_int_t len = (mp_int_t)s->len;
    mp_int_t slen = (mp_int_t)sub->len;
    mp_int_t i;

    if (start < 0) start += len;
    if (start < 0) start = 0;
    if (start > len) start = len;
    if (end < 0) end += len;
    if (end < 0) end = 0;
    if (end > len) end = len;
    if (slen == 0) return rev ? end : start;
    if (end - start < slen) return -1;
    if (!rev) {
        for (i = start; i + slen <= end; i++) {
            if (mem_eq(&s->buf[i], sub->buf, (uint16_t)slen)) return i;
        }
    } else {
        for (i = end - slen; i >= start; i--) {
            if (mem_eq(&s->buf[i], sub->buf, (uint16_t)slen)) return i;
        }
    }
    return -1;
}

static MpValue str_find_common(const MpCall *call, int rev, int raise_err)
{
    MpStr *s = self_str(call);
    MpStr *sub;
    mp_int_t start = 0, end;
    mp_int_t r;
    if (!s) return mp_none();
    if (!nargs(call, 1, 3)) return mp_none();
    if (call->args[0].type != MP_STR || !call->args[0].u.p) {
        mp_error_set(msg_must_be_str);
        return mp_none();
    }
    sub = (MpStr *)call->args[0].u.p;
    end = (mp_int_t)s->len;
    if (call->nargs >= 2 && !need_int(call->args[1], &start)) return mp_none();
    if (call->nargs >= 3 && !need_int(call->args[2], &end)) return mp_none();
    r = str_find_core(s, sub, start, end, rev);
    if (r < 0 && raise_err) {
        mp_error_set(msg_substring_not_found);
        return mp_none();
    }
    return mp_int(r);
}

static MpValue m_str_find(const MpCall *call) { return str_find_common(call, 0, 0); }
static MpValue m_str_rfind(const MpCall *call) { return str_find_common(call, 1, 0); }
static MpValue m_str_index(const MpCall *call) { return str_find_common(call, 0, 1); }

static MpValue m_str_count(const MpCall *call)
{
    MpStr *s = self_str(call);
    MpStr *sub;
    uint16_t i;
    mp_int_t count = 0;
    if (!s) return mp_none();
    if (!nargs(call, 1, 1)) return mp_none();
    if (call->args[0].type != MP_STR || !call->args[0].u.p) {
        mp_error_set(msg_must_be_str);
        return mp_none();
    }
    sub = (MpStr *)call->args[0].u.p;
    if (sub->len == 0u) return mp_int((mp_int_t)s->len + 1);
    i = 0;
    while (i + sub->len <= s->len) {
        if (mem_eq(&s->buf[i], sub->buf, sub->len)) {
            count++;
            i = (uint16_t)(i + sub->len);
        } else {
            i++;
        }
    }
    return mp_int(count);
}

static MpValue str_affix_common(const MpCall *call, int is_end)
{
    MpStr *s = self_str(call);
    MpStr *pre;
    mp_int_t start = 0, end;
    if (!s) return mp_none();
    if (!nargs(call, 1, 3)) return mp_none();
    if (call->args[0].type != MP_STR || !call->args[0].u.p) {
        mp_error_set(msg_must_be_str);
        return mp_none();
    }
    pre = (MpStr *)call->args[0].u.p;
    end = (mp_int_t)s->len;
    if (call->nargs >= 2 && !need_int(call->args[1], &start)) return mp_none();
    if (call->nargs >= 3 && !need_int(call->args[2], &end)) return mp_none();
    if (start < 0) start += (mp_int_t)s->len;
    if (start < 0) start = 0;
    if (start > (mp_int_t)s->len) start = (mp_int_t)s->len;
    if (end < 0) end += (mp_int_t)s->len;
    if (end < 0) end = 0;
    if (end > (mp_int_t)s->len) end = (mp_int_t)s->len;
    if (end - start < (mp_int_t)pre->len) return mp_bool(0);
    if (!is_end) {
        return mp_bool(mem_eq(&s->buf[start], pre->buf, pre->len));
    }
    return mp_bool(mem_eq(&s->buf[end - (mp_int_t)pre->len], pre->buf, pre->len));
}

static MpValue m_str_startswith(const MpCall *call) { return str_affix_common(call, 0); }
static MpValue m_str_endswith(const MpCall *call) { return str_affix_common(call, 1); }

static MpValue m_str_replace(const MpCall *call)
{
    MpStr *s = self_str(call);
    const char *oldp, *newp;
    uint16_t oldn, newn;
    mp_int_t maxcount = -1;
    uint16_t occ = 0, i, outlen, k = 0, used = 0;
    char *buf;
    MpValue r;

    if (!s) return mp_none();
    if (!nargs(call, 2, 3)) return mp_none();
    if (!str_arg(call->args[0], &oldp, &oldn) ||
        !str_arg(call->args[1], &newp, &newn)) {
        mp_error_set("expected str");
        return mp_none();
    }
    if (call->nargs == 3 && !need_int(call->args[2], &maxcount)) return mp_none();
    i = 0;
    if (oldn == 0u) {
        occ = s->len + 1u;
        if (maxcount >= 0 && maxcount < (mp_int_t)occ) occ = (uint16_t)maxcount;
    } else {
        while (oldn <= s->len - i && (maxcount < 0 || (mp_int_t)occ < maxcount)) {
            if (mem_eq(&s->buf[i], oldp, oldn)) {
                occ++;
                i += oldn;
            } else {
                i++;
            }
        }
    }
    if (!occ) return mp_retain(call->self);
    {
        uint32_t total = (uint32_t)s->len +
                         (uint32_t)occ * ((int32_t)newn - (int32_t)oldn);
        if (total > 65534u) {
            mp_error_set("string too long");
            return mp_none();
        }
        outlen = (uint16_t)total;
    }
    r = mp_str_alloc(outlen);
    if (r.type != MP_STR) return mp_none();
    buf = ((MpStr *)r.u.p)->buf;
    i = 0;
    while (i < s->len || k < occ) {
        if (k < occ && mem_eq(&s->buf[i], oldp, oldn)) {
            uint16_t j;
            for (j = 0; j < newn; j++) buf[used++] = newp[j];
            k++;
            if (oldn) {
                i += oldn;
                continue;
            }
        }
        if (i < s->len) buf[used++] = s->buf[i++];
    }
    return r;
}

static MpValue m_str_split(const MpCall *call)
{
    MpStr *s = self_str(call);
    MpValue lst;
    const char *sep = NULL;
    uint16_t seplen = 0;
    int has_sep = 0;
    mp_int_t maxsplit = -1;
    uint16_t i;

    if (!s) return mp_none();
    if (!nargs(call, 0, 2)) return mp_none();
    if (call->nargs >= 1 && call->args[0].type != MP_NONE) {
        if (!str_arg(call->args[0], &sep, &seplen)) {
            mp_error_set("sep must be str or None");
            return mp_none();
        }
        if (seplen == 0u) {
            mp_error_set(msg_empty_separator);
            return mp_none();
        }
        has_sep = 1;
    }
    if (call->nargs >= 2 && !need_int(call->args[1], &maxsplit)) return mp_none();
    lst = mp_list_new(4u);
    if (lst.type != MP_LIST) return mp_none();

    if (has_sep) {
        uint16_t start = 0;
        mp_int_t splits = 0;
        i = 0;
        while (i + seplen <= s->len) {
            if (maxsplit >= 0 && splits >= maxsplit) break;
            if (mem_eq(&s->buf[i], sep, seplen)) {
                if (!append_str(lst, s->buf + start, (uint16_t)(i - start))) {
                    mp_release(lst);
                    return mp_none();
                }
                splits++;
                i = (uint16_t)(i + seplen);
                start = i;
            } else {
                i++;
            }
        }
        if (!append_str(lst, s->buf + start, (uint16_t)(s->len - start))) {
            mp_release(lst);
            return mp_none();
        }
    } else {
        mp_int_t parts = 0;
        i = 0;
        while (i < s->len) {
            uint16_t st;
            while (i < s->len && is_ws(s->buf[i])) i++;
            if (i >= s->len) break;
            if (maxsplit >= 0 && parts >= maxsplit) {
                if (!append_str(lst, s->buf + i, (uint16_t)(s->len - i))) {
                    mp_release(lst);
                    return mp_none();
                }
                break;
            }
            st = i;
            while (i < s->len && !is_ws(s->buf[i])) i++;
            if (!append_str(lst, s->buf + st, (uint16_t)(i - st))) {
                mp_release(lst);
                return mp_none();
            }
            parts++;
        }
    }
    return lst;
}

static MpValue m_str_join(const MpCall *call)
{
    MpStr *sep = self_str(call);
    MpValue it;
    mp_int_t n, i;
    uint32_t total = 0;
    char *buf;
    uint16_t used = 0;
    MpValue r;

    if (!sep) return mp_none();
    if (!nargs(call, 1, 1)) return mp_none();
    if (!iter_len(call->args[0], &n)) return mp_none();
    for (i = 0; i < n; i++) {
        uint16_t sl;
        const char *sp;
        if (!mp_seq_get(call->args[0], i, &it)) {
            mp_error_set("iteration failed");
            return mp_none();
        }
        if (!str_arg(it, &sp, &sl)) {
            mp_release(it);
            mp_error_set(msg_sequence_item_expected_str);
            return mp_none();
        }
        total += sl;
        mp_release(it);
        if (i + 1 < n) total += sep->len;
    }
    if (total > 65534u) {
        mp_error_set("string too long");
        return mp_none();
    }
    r = mp_str_alloc((uint16_t)total);
    if (r.type != MP_STR) return mp_none();
    buf = ((MpStr *)r.u.p)->buf;
    for (i = 0; i < n; i++) {
        uint16_t sl;
        const char *sp;
        if (!mp_seq_get(call->args[0], i, &it)) {
            mp_release(r);
            return mp_none();
        }
        str_arg(it, &sp, &sl);
        {
            uint16_t k;
            for (k = 0; k < sl; k++) buf[used++] = sp[k];
        }
        mp_release(it);
        if (i + 1 < n) {
            uint16_t k;
            for (k = 0; k < sep->len; k++) buf[used++] = sep->buf[k];
        }
    }
    return r;
}

static MpValue str_pred_common(const MpCall *call, int mode)
{
    MpStr *s = self_str(call);
    uint16_t i;
    if (!s) return mp_none();
    if (!nargs(call, 0, 0)) return mp_none();
    if (s->len == 0u) return mp_bool(0);
    for (i = 0; i < s->len; i++) {
        char c = s->buf[i];
        if (mode == 0 && !is_digit_c(c)) return mp_bool(0);
        if (mode == 1 && !is_alpha_c(c)) return mp_bool(0);
        if (mode == 2 && !is_ws(c)) return mp_bool(0);
    }
    return mp_bool(1);
}

static MpValue m_str_isdigit(const MpCall *call) { return str_pred_common(call, 0); }
static MpValue m_str_isalpha(const MpCall *call) { return str_pred_common(call, 1); }
static MpValue m_str_isspace(const MpCall *call) { return str_pred_common(call, 2); }

/* ------------------------------------------------------------------------- */
/* dict methods                                                              */
/* ------------------------------------------------------------------------- */
static MpDict *self_dict(const MpCall *c)
{
    if (c->self.type != MP_DICT || !c->self.u.p) {
        mp_error_set(msg_invalid_dict);
        return NULL;
    }
    return (MpDict *)c->self.u.p;
}

static MpValue m_dict_get(const MpCall *call)
{
    MpValue out;
    if (!nargs(call, 1, 2)) return mp_none();
    if (!self_dict(call)) return mp_none();
    if (mp_dict_get(call->self, call->args[0], &out)) {
        return out;
    }
    if (call->nargs == 2) return mp_retain(call->args[1]);
    return mp_none();
}

static MpValue dict_keys_or_values(const MpCall *call, int want_values)
{
    MpDict *d;
    MpDictEnt *es;
    MpValue lst;
    uint16_t i;
    if (!nargs(call, 0, 0)) return mp_none();
    d = self_dict(call);
    if (!d) return mp_none();
    es = (MpDictEnt *)d->ents;
    lst = mp_list_new(d->len ? d->len : 1u);
    if (lst.type != MP_LIST) return mp_none();
    for (i = 0; i < d->len; i++) {
        MpValue v = want_values ? es[i].val : es[i].key;
        if (!append_val(lst, v)) {
            mp_release(lst);
            return mp_none();
        }
    }
    return lst;
}

static MpValue m_dict_keys(const MpCall *call) { return dict_keys_or_values(call, 0); }
static MpValue m_dict_values(const MpCall *call) { return dict_keys_or_values(call, 1); }

static MpValue m_dict_items(const MpCall *call)
{
    MpDict *d;
    MpDictEnt *es;
    MpValue lst;
    uint16_t i;
    if (!nargs(call, 0, 0)) return mp_none();
    d = self_dict(call);
    if (!d) return mp_none();
    es = (MpDictEnt *)d->ents;
    lst = mp_list_new(d->len ? d->len : 1u);
    if (lst.type != MP_LIST) return mp_none();
    for (i = 0; i < d->len; i++) {
        MpValue tv = mp_tuple_new(2u);
        MpTuple *tp;
        if (tv.type != MP_TUPLE) {
            mp_release(lst);
            return mp_none();
        }
        tp = (MpTuple *)tv.u.p;
        tp->items[0] = mp_retain(es[i].key);
        tp->items[1] = mp_retain(es[i].val);
        if (!append_val(lst, tv)) {
            mp_release(tv);
            mp_release(lst);
            return mp_none();
        }
        mp_release(tv);
    }
    return lst;
}

static MpValue m_dict_pop(const MpCall *call)
{
    MpValue out;
    if (!nargs(call, 1, 2)) return mp_none();
    if (!self_dict(call)) return mp_none();
    if (mp_dict_get(call->self, call->args[0], &out)) {
        mp_dict_del(call->self, call->args[0]);
        return out;
    }
    if (call->nargs == 2) return mp_retain(call->args[1]);
    mp_error_set("KeyError");
    return mp_none();
}

static MpValue m_dict_clear(const MpCall *call)
{
    MpDict *d;
    MpDictEnt *es;
    uint16_t i;
    if (!nargs(call, 0, 0)) return mp_none();
    d = self_dict(call);
    if (!d) return mp_none();
    es = (MpDictEnt *)d->ents;
    for (i = 0; i < d->len; i++) {
        mp_release(es[i].key);
        mp_release(es[i].val);
    }
    d->len = 0;
    return mp_none();
}

static MpValue m_dict_update(const MpCall *call)
{
    MpValue other;
    if (!nargs(call, 1, 1)) return mp_none();
    if (!self_dict(call)) return mp_none();
    other = call->args[0];
    if (other.type == MP_DICT && other.u.p) {
        MpDict *od = (MpDict *)other.u.p;
        MpDictEnt *es = (MpDictEnt *)od->ents;
        uint16_t i;
        for (i = 0; i < od->len; i++) {
            if (mp_dict_set(call->self, es[i].key, es[i].val) != 0) {
                return mp_none();
            }
        }
        return mp_none();
    }
    mp_error_set("update() expects a dict");
    return mp_none();
}

/* ------------------------------------------------------------------------- */
/* Tables / lookup / modules                                                 */
/* ------------------------------------------------------------------------- */
typedef struct {
    const char *name;
    MpNativeFn  fn;
    uint8_t     type;
} MpMethodEnt;

static const MpMethodEnt methods[] = {
    { "append",    m_list_append,     MP_LIST },
    { "pop",       m_list_pop,        MP_LIST },
    { "clear",     m_list_clear,      MP_LIST },
    { "insert",    m_list_insert,     MP_LIST },
    { "remove",    m_list_remove,     MP_LIST },
    { "index",     m_seq_index,       MP_LIST },
    { "count",     m_seq_count,       MP_LIST },
    { "reverse",   m_list_reverse,    MP_LIST },
    { "extend",    m_list_extend,     MP_LIST },
    { "sort",      m_list_sort,       MP_LIST },
    { "index",     m_seq_index,       MP_TUPLE },
    { "count",     m_seq_count,       MP_TUPLE },
    { "upper",     m_str_upper,       MP_STR },
    { "lower",     m_str_lower,       MP_STR },
    { "strip",     m_str_strip,       MP_STR },
    { "lstrip",    m_str_lstrip,      MP_STR },
    { "rstrip",    m_str_rstrip,      MP_STR },
    { "find",      m_str_find,        MP_STR },
    { "rfind",     m_str_rfind,       MP_STR },
    { "index",     m_str_index,       MP_STR },
    { "count",     m_str_count,       MP_STR },
    { "startswith", m_str_startswith, MP_STR },
    { "endswith",  m_str_endswith,    MP_STR },
    { "replace",   m_str_replace,     MP_STR },
    { "split",     m_str_split,       MP_STR },
    { "join",      m_str_join,        MP_STR },
    { "isdigit",   m_str_isdigit,     MP_STR },
    { "isalpha",   m_str_isalpha,     MP_STR },
    { "isspace",   m_str_isspace,     MP_STR },
    { "encode",    m_str_encode,      MP_STR },
    { "decode",    m_bytes_decode,    MP_BYTES },
    { "hex",       m_bytes_hex,       MP_BYTES },
    { "get",       m_dict_get,        MP_DICT },
    { "keys",      m_dict_keys,       MP_DICT },
    { "values",    m_dict_values,     MP_DICT },
    { "items",     m_dict_items,      MP_DICT },
    { "pop",       m_dict_pop,        MP_DICT },
    { "clear",     m_dict_clear,      MP_DICT },
    { "update",    m_dict_update,     MP_DICT },
};

MpNativeFn mp_method_lookup(MpValue obj, const char *name)
{
    uint16_t i;
    uint16_t n;
    if (!name) return NULL;
    if (obj.type == MP_INSTANCE) {
        return obj.u.p ? mp_machine_method_lookup(((MpInstance *)obj.u.p)->cls, name)
                       : NULL;
    }
#if MP_ENABLE_VFS
    if (obj.type == MP_FILE) {
        return mp_file_method(name);
    }
#endif
    n = (uint16_t)(sizeof(methods) / sizeof(methods[0]));
    for (i = 0; i < n; i++) {
        if (methods[i].type == obj.type && streq(methods[i].name, name)) {
            return methods[i].fn;
        }
    }
    return NULL;
}

static const MpModuleEnt builtins[] = {
    MP_ENT_NATIVE_("print",   bi_print),
    MP_ENT_NATIVE_("len",     bi_len),
    MP_ENT_NATIVE_("range",   bi_range),
    MP_ENT_NATIVE_("int",     bi_int),
    MP_ENT_NATIVE_("float",   bi_float),
    MP_ENT_NATIVE_("str",     bi_str),
    MP_ENT_NATIVE_("bytes",   bi_bytes),
    MP_ENT_NATIVE_("repr",    bi_repr),
    MP_ENT_NATIVE_("bool",    bi_bool),
    MP_ENT_NATIVE_("type",    bi_type),
#if MP_ENABLE_EVAL_EXEC
    MP_ENT_NATIVE_("eval",    bi_eval),
    MP_ENT_NATIVE_("exec",    bi_exec),
#endif
    MP_ENT_NATIVE_("abs",     bi_abs),
    MP_ENT_NATIVE_("list",    bi_list),
    MP_ENT_NATIVE_("tuple",   bi_tuple),
    MP_ENT_NATIVE_("dict",    bi_dict),
    MP_ENT_NATIVE_("min",     bi_min),
    MP_ENT_NATIVE_("max",     bi_max),
    MP_ENT_NATIVE_("sum",     bi_sum),
    MP_ENT_NATIVE_("any",     bi_any),
    MP_ENT_NATIVE_("all",     bi_all),
    MP_ENT_NATIVE_("round",   bi_round),
    MP_ENT_NATIVE_("chr",     bi_chr),
    MP_ENT_NATIVE_("ord",     bi_ord),
    MP_ENT_NATIVE_("hex",     bi_hex),
    MP_ENT_NATIVE_("bin",     bi_bin),
    MP_ENT_NATIVE_("oct",     bi_oct),
    MP_ENT_NATIVE_("sorted",  bi_sorted),
    MP_ENT_NATIVE_("reversed", bi_reversed),
    MP_ENT_NATIVE_("enumerate", bi_enumerate),
    MP_ENT_NATIVE_("zip",     bi_zip),
#if MP_ENABLE_VFS
    MP_ENT_NATIVE_("open",    mp_vfs_open),
#endif
};

const MpNative *mp_native_lookup(const MpModuleEnt *ents, uint16_t count,
                                 const char *name)
{
    uint16_t i;
    for (i = 0; i < count; i++) {
        if (streq(ents[i].name, name)) return &ents[i].native;
    }
    return NULL;
}

int mp_builtin_get(const char *name, MpValue *out)
{
    const MpNative *fn;
    if (!name || !out) return 0;
    fn = mp_native_lookup(builtins, sizeof(builtins) / sizeof(builtins[0]), name);
    if (!fn) return 0;
    out->type = MP_NATIVE;
    out->u.p = (void *)fn;
    return 1;
}

int mp_import_module(const char *name, MpValue *out)
{
    const MpModule *mod = NULL;
    MpValue v;

    if (!name) {
        mp_error_set("no module named ''");
        return -1;
    }
    if (streq(name, "machine")) mod = &mp_module_machine;
    else if (streq(name, "time") || streq(name, "utime")) mod = &mp_module_time;
    else if (streq(name, "sys")) mod = &mp_module_sys;
#if (MP_FS_BACKEND != MP_FS_NONE)
    else if (streq(name, "fs")) mod = &mp_module_fs;
#endif
#if MP_ENABLE_MATH
    else if (streq(name, "math")) mod = &mp_module_math;
#endif
#if MP_ENABLE_GC
    else if (streq(name, "gc")) mod = &mp_module_gc;
#endif
#if MP_ENABLE_OS
    else if (streq(name, "os")) mod = &mp_module_os;
#endif

    if (!mod) {
        static char ebuf[96];
        uint16_t i = 0, j = 0;
        const char *pre = "no module named '";
        while (pre[i]) {
            ebuf[i] = pre[i];
            i++;
        }
        while (name[j] && i < 94u) ebuf[i++] = name[j++];
        ebuf[i++] = '\'';
        ebuf[i] = '\0';
        mp_error_set(ebuf);
        return -1;
    }
    v.type = MP_MODULE;
    v.u.p = (void *)mod;
    *out = mp_retain(v);
    return 0;
}

void mp_builtins_init(void)
{
    /* Builtins live in the static native table. */
}