/*
 * AST evaluator for the STC32G MicroPython-compatible firmware.
 *
 * Tree-walking interpreter with reference-counted values.  Globals and frame
 * locals own references; AST nodes live in the arena until soft reset.
 */
#include "mpy.h"
#include "mp_ast.h"
#include "mp_vfs.h"

#if defined(__C251__)
#pragma FUNCTIONS (reentrant)   /* evaluator recurses / re-enters via callbacks */
#endif

/* Execution status codes */
enum {
    ST_OK = 0,
    ST_ERR,
    ST_BREAK,
    ST_CONTINUE,
    ST_RETURN
};

typedef struct LocalSlot {
    const char *name;
    MpValue     val;
} LocalSlot;

typedef struct EvalFrame {
    MpNode    *def;
    MpValue    ret;
    uint16_t   nlocals;
    uint16_t   nglobals;
    uint8_t    is_fn;
    uint8_t    has_return;
    uint8_t    loop_depth;
    LocalSlot  locals[MP_MAX_LOCALS];
    const char *globals[MP_MAX_LOCALS];
} EvalFrame;

static EvalFrame g_frames[MP_MAX_DEPTH];
static uint16_t  g_depth;
static uint16_t  g_expr_depth;
#define MAX_EXPR_DEPTH 48u

/* Exception handling state.  mp_error/mp_error_msg/mp_exc_type hold the
 * currently propagating error; the try statement snapshots them into
 * ExcSnap and clears mp_error while handlers/else/finally run. */
typedef struct ExcSnap {
    uint8_t  type;
    uint16_t line;
    char     msg[96];
} ExcSnap;

static uint8_t  g_handled_active;
static uint8_t  g_handled_type;
static uint16_t g_handled_line;
static char     g_handled_msg[96];

/* ------------------------------------------------------------------------- */
/* Small helpers                                                             */
/* ------------------------------------------------------------------------- */

static int str_eq(const char *a, const char *b)
{
    if (a == NULL || b == NULL) {
        return a == b;
    }
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static uint16_t put_s(char *buf, uint16_t i, const char *s)
{
    if (s != NULL) {
        while (*s != '\0' && i < 95u) {
            buf[i++] = *s++;
        }
    }
    return i;
}

static void snap_copy_msg(char *dst, const char *src)
{
    uint16_t i = 0;
    if (src != NULL) {
        while (i < 95u && src[i] != '\0') {
            dst[i] = src[i];
            i++;
        }
    }
    dst[i] = '\0';
}

static void exc_snapshot(ExcSnap *s)
{
    s->type = mp_exc_type;
    s->line = mp_error_line;
    snap_copy_msg(s->msg, mp_error_msg);
}

static void exc_restore_snap(const ExcSnap *s)
{
    mp_exc_restore(s->type, s->line, s->msg);
}

static void error_name(const char *pre, const char *name, const char *post)
{
    char buf[96];
    uint16_t i;

    if (mp_error) {
        return;
    }
    i = put_s(buf, 0, pre);
    i = put_s(buf, i, name);
    i = put_s(buf, i, post);
    buf[i] = '\0';
    mp_error_set(buf);
}

static void set_none(MpValue *o)
{
    o->type = MP_NONE;
    o->u.i = 0;
}

static void set_int(MpValue *o, mp_int_t x)
{
    o->type = MP_INT;
    o->u.i = x;
}

static void set_float(MpValue *o, float x)
{
    o->type = MP_FLOAT;
    o->u.f = x;
}

static void set_bool(MpValue *o, int x)
{
    o->type = MP_BOOL;
    o->u.i = x ? 1 : 0;
}

static void relp(MpValue *v)
{
    mp_release(*v);
}

static void set_ret(MpValue *o, const MpValue *v)
{
    *o = mp_retain(*v);
}

static void note_line(uint16_t line)
{
    if (mp_error && mp_error_line == 0u && line != 0u) {
        mp_error_line = line;
    }
}

static int check_interrupt(uint16_t line)
{
    /* Dispatch timer callbacks in main context at safe statement boundaries. */
    if (!mp_error) {
        mp_machine_poll_timers();
        if (mp_error) {
            note_line(line);
            return 1;
        }
    }
    if (mp_interrupt) {
        mp_interrupt = 0;
        if (!mp_error) {
            mp_error_set_line(line, "KeyboardInterrupt");
        }
        return 1;
    }
    return 0;
}

static int is_intlike(uint8_t t)
{
    return t == MP_INT || t == MP_BOOL;
}

static int is_numeric(uint8_t t)
{
    return t == MP_INT || t == MP_BOOL || t == MP_FLOAT;
}

static float val_float(MpValue v)
{
    return v.type == MP_FLOAT ? v.u.f : (float)v.u.i;
}

static int is_expr_kind(uint8_t k)
{
    return (k >= N_INT && k <= N_TERNARY) || k == N_BYTES;
}

static void rel_vals(MpValue *v, uint16_t n)
{
    while (n > 0u) {
        n--;
        mp_release(v[n]);
    }
}

static void frame_init(EvalFrame *f, uint8_t is_fn, MpNode *def)
{
    f->def = def;
    set_none(&f->ret);
    f->nlocals = 0;
    f->nglobals = 0;
    f->is_fn = is_fn;
    f->has_return = 0;
    f->loop_depth = 0;
}

static void frame_clear_locals(EvalFrame *f)
{
    uint16_t i;
    for (i = 0; i < f->nlocals; i++) {
        relp(&f->locals[i].val);
    }
    f->nlocals = 0;
    relp(&f->ret);
    f->has_return = 0;
}

static EvalFrame *cur_frame(void)
{
    return &g_frames[g_depth == 0u ? 0u : g_depth - 1u];
}

static int frame_declares_global(EvalFrame *f, const char *name)
{
    uint16_t i;
    if (!f->is_fn) {
        return 0;
    }
    for (i = 0; i < f->nglobals; i++) {
        if (str_eq(f->globals[i], name)) {
            return 1;
        }
    }
    return 0;
}

static LocalSlot *frame_find_local(EvalFrame *f, const char *name)
{
    uint16_t i;
    for (i = 0; i < f->nlocals; i++) {
        if (str_eq(f->locals[i].name, name)) {
            return &f->locals[i];
        }
    }
    return NULL;
}

/* ------------------------------------------------------------------------- */
/* Variables                                                                 */
/* ------------------------------------------------------------------------- */

static int var_get(const char *name, MpValue *out)
{
    EvalFrame *f = cur_frame();
    LocalSlot *slot;

    if (f->is_fn && !frame_declares_global(f, name)) {
        slot = frame_find_local(f, name);
        if (slot != NULL) {
            set_ret(out, &slot->val);
            return 1;
        }
    }
    if (mp_global_get(name, out)) {
        return 1;
    }
    if (mp_builtin_get(name, out)) {
        return 1;
    }
    if (mp_exc_lookup(name) != MP_EXC_NONE || str_eq(name, "OSError")) {
        *out = mp_str_cstr(name);
        return 1;
    }
    return 0;
}

static int var_set(const char *name, MpValue v)
{
    EvalFrame *f = cur_frame();
    LocalSlot *slot;

    if (f->is_fn && !frame_declares_global(f, name)) {
        slot = frame_find_local(f, name);
        if (slot != NULL) {
            MpValue old = slot->val;
            set_ret(&slot->val, &v);
            relp(&old);
            return 0;
        }
        if (f->nlocals >= MP_MAX_LOCALS) {
            mp_error_set("too many local variables");
            return -1;
        }
        f->locals[f->nlocals].name = name;
        set_ret(&f->locals[f->nlocals].val, &v);
        f->nlocals++;
        return 0;
    }
    return mp_global_set(name, v);
}

static int var_del(const char *name)
{
    EvalFrame *f = cur_frame();
    LocalSlot *slot;
    MpValue tmp;

    if (f->is_fn && !frame_declares_global(f, name)) {
        slot = frame_find_local(f, name);
        if (slot != NULL) {
            uint16_t idx = (uint16_t)(slot - f->locals);
            relp(&slot->val);
            f->nlocals--;
            if (idx < f->nlocals) {
                f->locals[idx] = f->locals[f->nlocals];
            }
            return 0;
        }
    }
    if (mp_global_get(name, &tmp)) {
        relp(&tmp);
        if (mp_global_del(name) != 0) {
            return 0;
        }
    }
    error_name("name '", name, "' is not defined");
    return -1;
}

static void frame_declare_global(EvalFrame *f, const char *name)
{
    uint16_t i;
    LocalSlot *slot;

    if (!f->is_fn) {
        return;
    }
    for (i = 0; i < f->nglobals; i++) {
        if (str_eq(f->globals[i], name)) {
            return;
        }
    }
    if (f->nglobals >= MP_MAX_LOCALS) {
        mp_error_set("too many global declarations");
        return;
    }
    f->globals[f->nglobals++] = name;
    slot = frame_find_local(f, name);
    if (slot != NULL) {
        uint16_t idx = (uint16_t)(slot - f->locals);
        relp(&slot->val);
        f->nlocals--;
        f->locals[idx] = f->locals[f->nlocals];
    }
}

/* ------------------------------------------------------------------------- */
/* Forward declarations                                                      */
/* ------------------------------------------------------------------------- */

static void eval_expr(MpNode *n, MpValue *out);
static int exec_stmt(MpNode *n, EvalFrame *f);
static int exec_list(MpNode *s, EvalFrame *f);
static void do_getattr(MpValue obj, const char *name, MpNode *ctx,
                       MpValue *out);

/* ------------------------------------------------------------------------- */
/* Attribute lookup                                                          */
/* ------------------------------------------------------------------------- */

static void do_getattr(MpValue obj, const char *name, MpNode *ctx,
                       MpValue *out)
{
    if (mp_error) {
        set_none(out);
        return;
    }
    if (obj.type == MP_MODULE && obj.u.p != NULL) {
        MpModule *m = (MpModule *)obj.u.p;
        uint16_t i;
        const MpNative *fn = mp_native_lookup(m->ents, m->nents, name);
        if (fn != NULL) {
            out->type = MP_NATIVE;
            out->u.p = (void *)fn;
            return;
        }
        for (i = 0; i < m->nattrs; i++) {
            const MpModuleAttr *a = &m->attrs[i];
            if (!str_eq(a->name, name)) continue;
            switch (a->type) {
            case MP_INT:    set_int(out, a->i); return;
            case MP_FLOAT:  set_float(out, a->f); return;
            case MP_BOOL:   set_bool(out, a->i != 0); return;
            case MP_STR:    *out = mp_str_cstr((const char *)a->ptr); return;
            case MP_MODULE:
                out->type = MP_MODULE;
                out->u.p = (void *)a->ptr;  /* static submodule */
                return;
            }
        }
        error_name("module has no attribute '", name, "'");
        note_line(ctx ? ctx->line : 0u);
        set_none(out);
        return;
    }
    if (obj.type == MP_OSERROR) {
        if (mp_oserror_attr(obj, name, out)) {
            if (mp_error) {
                note_line(ctx ? ctx->line : 0u);
                set_none(out);
            }
            return;
        }
    }
#if MP_ENABLE_VFS
    if (obj.type == MP_FILE) {
        if (mp_file_attr(obj, name, out)) {
            if (mp_error) {
                note_line(ctx ? ctx->line : 0u);
                set_none(out);
            }
            return;
        }
    }
#endif
    {
        MpNativeFn fn = mp_method_lookup(obj, name);
        if (fn != NULL) {
            *out = mp_method_new(fn, obj);
            return;
        }
    }
    error_name("object has no attribute '", name, "'");
    note_line(ctx ? ctx->line : 0u);
    set_none(out);
}

/* ------------------------------------------------------------------------- */
/* Arithmetic and strings                                                    */
/* ------------------------------------------------------------------------- */

static float float_floor(float x)
{
    mp_int_t i = (mp_int_t)x;
    if (x < 0.0f && (float)i != x) {
        i--;
    }
    return (float)i;
}

static void str_concat(MpValue a, MpValue b, MpValue *out)
{
    MpStr *sa = (MpStr *)a.u.p;
    MpStr *sb = (MpStr *)b.u.p;
    uint32_t total;
    char *buf;
    uint16_t i;

    if (sa == NULL || sb == NULL) {
        mp_error_set("invalid string");
        set_none(out);
        return;
    }
    total = (uint32_t)sa->len + (uint32_t)sb->len;
    if (total > 65534u) {
        mp_error_set("string too long");
        set_none(out);
        return;
    }
    *out = mp_str_alloc((uint16_t)total);
    if (out->type != MP_STR) return;
    out->type = ((MpStr *)out->u.p)->h.type = a.type;
    buf = ((MpStr *)out->u.p)->buf;
    for (i = 0; i < sa->len; i++) {
        buf[i] = sa->buf[i];
    }
    for (i = 0; i < sb->len; i++) {
        buf[sa->len + i] = sb->buf[i];
    }
}

static int seq_add(MpValue *res, int is_tuple, uint16_t pos, MpValue *item)
{
    if (is_tuple) {
        ((MpTuple *)res->u.p)->items[pos] = *item;
        return 0;
    }
    {
        int rc = mp_list_append(*res, *item);
        mp_release(*item);
        return rc;
    }
}

static void seq_concat(MpValue a, MpValue b, MpValue *out)
{
    int is_tuple = (a.type == MP_TUPLE);
    mp_int_t na = mp_seq_len(a);
    mp_int_t nb = mp_seq_len(b);
    MpValue res, item;
    uint16_t n, pass, i, k = 0;

    if (na < 0 || nb < 0) {
        mp_error_set(is_tuple ? "invalid tuple" : "invalid list");
        set_none(out);
        return;
    }
    if (na + nb > 65535) {
        mp_error_set(is_tuple ? "tuple too large" : "list too large");
        set_none(out);
        return;
    }
    n = (uint16_t)(na + nb);
    res = is_tuple ? mp_tuple_new(n) : mp_list_new(n);
    if (res.type != (is_tuple ? MP_TUPLE : MP_LIST)) {
        set_none(out);
        return;
    }
    for (pass = 0; pass < 2u; pass++) {
        MpValue seq = (pass == 0u) ? a : b;
        mp_int_t len = (pass == 0u) ? na : nb;
        for (i = 0; i < (uint16_t)len; i++) {
            if (!mp_seq_get(seq, i, &item)) {
                mp_error_set("index out of range");
                relp(&res);
                set_none(out);
                return;
            }
            if (seq_add(&res, is_tuple, k, &item) != 0) {
                relp(&res);
                set_none(out);
                return;
            }
            k++;
        }
    }
    *out = res;
}

/* Integer power with overflow detection (returns 0 if the result would not
 * fit in mp_int_t; the caller then falls back to a float result). */
static int int_pow_try(mp_int_t base, mp_int_t exp, mp_int_t *out)
{
    mp_uint_t mag = 1u;
    mp_uint_t b;
    int neg = 0;
    mp_int_t e = exp;

    if (base < 0) {
        b = (mp_uint_t)0u - (mp_uint_t)base;
        if (e & 1) neg = 1;
    } else {
        b = (mp_uint_t)base;
    }
    while (e > 0) {
        if (e & 1) {
            if (b != 0u && mag > 2147483647u / b) return 0;
            mag *= b;
        }
        e >>= 1;
        if (e > 0) {
            if (b != 0u && b > 2147483647u / b) {
                /* squaring would overflow; only safe if remaining bits are 0 */
                if (e != 0) return 0;
            }
            b *= b;
        }
    }
    if (neg) {
        if (mag > 2147483648u) return 0;
        *out = (mag == 2147483648u) ? (mp_int_t)0x80000000L : -(mp_int_t)mag;
    } else {
        if (mag > 2147483647u) return 0;
        *out = (mp_int_t)mag;
    }
    return 1;
}

static float float_pow_int(float base, mp_int_t exp)
{
    float r = 1.0f;
    mp_uint_t e;
    int neg = exp < 0;

    e = neg ? ((mp_uint_t)0u - (mp_uint_t)exp) : (mp_uint_t)exp;
    while (e > 0u) {
        if (e & 1u) r *= base;
        e >>= 1;
        if (e > 0u) base *= base;
    }
    if (neg) {
        if (r == 0.0f) {
            mp_error_set("0.0 cannot be raised to a negative power");
            return 0.0f;
        }
        r = 1.0f / r;
    }
    return r;
}

static void seq_repeat(MpValue seq, mp_int_t n, MpValue *out)
{
    mp_int_t len = mp_seq_len(seq);
    mp_int_t total, i;
    uint16_t k;

    if (len < 0) {
        mp_error_set("invalid sequence");
        set_none(out);
        return;
    }
    if (n <= 0 || len == 0) {
        if (seq.type == MP_STR || seq.type == MP_BYTES) {
            *out = mp_str_new("", 0);
            if (out->type == MP_STR) out->type = ((MpStr *)out->u.p)->h.type = seq.type;
        } else if (seq.type == MP_TUPLE) {
            *out = mp_tuple_new(0);
        } else {
            *out = mp_list_new(0);
        }
        return;
    }
    if (n > 65535 / len) {
        mp_error_set("sequence too large");
        set_none(out);
        return;
    }
    total = len * n;
    if (seq.type == MP_STR || seq.type == MP_BYTES) {
        MpStr *s = (MpStr *)seq.u.p;
        char *buf;
        *out = mp_str_alloc((uint16_t)total);
        if (out->type != MP_STR) return;
        out->type = ((MpStr *)out->u.p)->h.type = seq.type;
        buf = ((MpStr *)out->u.p)->buf;
        k = 0;
        while (n-- > 0) {
            uint16_t j;
            for (j = 0; j < s->len; j++) buf[k++] = s->buf[j];
        }
        return;
    }
    if (seq.type == MP_TUPLE) {
        MpValue res = mp_tuple_new((uint16_t)total);
        MpTuple *t;
        if (res.type != MP_TUPLE) {
            set_none(out);
            return;
        }
        t = (MpTuple *)res.u.p;
        for (i = 0; i < total; i++) {
            MpValue item;
            if (!mp_seq_get(seq, i % len, &item)) break;
            t->items[i] = item;
        }
        *out = res;
        return;
    }
    {
        MpValue res = mp_list_new((uint16_t)total);
        MpList *l;
        if (res.type != MP_LIST) {
            set_none(out);
            return;
        }
        l = (MpList *)res.u.p;
        for (i = 0; i < total; i++) {
            MpValue item;
            if (!mp_seq_get(seq, i % len, &item)) break;
            l->items[l->len++] = item;
        }
        *out = res;
        return;
    }
}

static void binary_op(uint8_t op, MpValue a, MpValue b, MpValue *out)
{
    int an = is_numeric(a.type);
    int bn = is_numeric(b.type);

    switch (op) {
    case OP_ADD:
        if (an && bn) {
            if (a.type == MP_FLOAT || b.type == MP_FLOAT) {
                set_float(out, val_float(a) + val_float(b));
            } else {
                set_int(out, (a).u.i + (b).u.i);
            }
            return;
        }
        if ((a.type == MP_STR || a.type == MP_BYTES) && a.type == b.type) {
            str_concat(a, b, out);
            return;
        }
        if ((a.type == MP_LIST && b.type == MP_LIST) ||
            (a.type == MP_TUPLE && b.type == MP_TUPLE)) {
            seq_concat(a, b, out);
            return;
        }
        mp_error_set("unsupported operand types for +");
        set_none(out);
        return;

    case OP_SUB:
        if (!an || !bn) {
            mp_error_set("unsupported operand types for -");
            set_none(out);
            return;
        }
        if (a.type == MP_FLOAT || b.type == MP_FLOAT) {
            set_float(out, val_float(a) - val_float(b));
        } else {
            set_int(out, (a).u.i - (b).u.i);
        }
        return;

    case OP_MUL:
        if (an && bn) {
            if (a.type == MP_FLOAT || b.type == MP_FLOAT) {
                set_float(out, val_float(a) * val_float(b));
            } else {
                set_int(out, (mp_int_t)((mp_uint_t)(a).u.i *
                                        (mp_uint_t)(b).u.i));
            }
            return;
        }
        if ((a.type == MP_STR || a.type == MP_BYTES || a.type == MP_LIST || a.type == MP_TUPLE) &&
            is_intlike(b.type)) {
            seq_repeat(a, b.u.i, out);
            return;
        }
        if ((b.type == MP_STR || b.type == MP_BYTES || b.type == MP_LIST || b.type == MP_TUPLE) &&
            is_intlike(a.type)) {
            seq_repeat(b, a.u.i, out);
            return;
        }
        mp_error_set("unsupported operand types for *");
        set_none(out);
        return;

    case OP_DIV:
        if (!an || !bn) {
            mp_error_set("unsupported operand types for /");
            set_none(out);
            return;
        }
        if (val_float(b) == 0.0f) {
            mp_error_set(msg_division_by_zero);
            set_none(out);
            return;
        }
        set_float(out, val_float(a) / val_float(b));
        return;

    case OP_FLOORDIV:
        if (!an || !bn) {
            mp_error_set("unsupported operand types for //");
            set_none(out);
            return;
        }
        if (a.type != MP_FLOAT && b.type != MP_FLOAT) {
            mp_int_t ia = (a).u.i;
            mp_int_t ib = (b).u.i;
            mp_int_t q, r;
            if (ib == 0) {
                mp_error_set(msg_division_by_zero);
                set_none(out);
                return;
            }
            if (ia == (mp_int_t)0x80000000L && ib == -1) {
                set_int(out, ia);
                return;
            }
            q = ia / ib;
            r = ia % ib;
            if (r != 0 && ((r < 0) != (ib < 0))) {
                q--;
            }
            set_int(out, q);
            return;
        }
        if (val_float(b) == 0.0f) {
            mp_error_set(msg_division_by_zero);
            set_none(out);
            return;
        }
        set_float(out, float_floor(val_float(a) / val_float(b)));
        return;

    case OP_MOD:
        if (!an || !bn) {
            mp_error_set("unsupported operand types for %");
            set_none(out);
            return;
        }
        if (a.type != MP_FLOAT && b.type != MP_FLOAT) {
            mp_int_t ia = (a).u.i;
            mp_int_t ib = (b).u.i;
            mp_int_t r;
            if (ib == 0) {
                mp_error_set(msg_division_by_zero);
                set_none(out);
                return;
            }
            if (ia == (mp_int_t)0x80000000L && ib == -1) {
                set_int(out, 0);
                return;
            }
            r = ia % ib;
            if (r != 0 && ((r < 0) != (ib < 0))) {
                r += ib;
            }
            set_int(out, r);
            return;
        }
        {
            float fa = val_float(a);
            float fb = val_float(b);
            if (fb == 0.0f) {
                mp_error_set(msg_division_by_zero);
                set_none(out);
                return;
            }
            set_float(out, fa - float_floor(fa / fb) * fb);
            return;
        }

    case OP_POW: {
        mp_int_t e;
        if (!an || !bn) {
            mp_error_set("unsupported operand types for **");
            set_none(out);
            return;
        }
        if (b.type == MP_FLOAT) {
            float bf = b.u.f;
            e = (mp_int_t)bf;
            if ((float)e != bf) {
                mp_error_set(msg_unsupported_exponent);
                set_none(out);
                return;
            }
        } else {
            e = b.u.i;
        }
        if (a.type != MP_FLOAT) {
            mp_int_t r;
            if (e >= 0 && int_pow_try(a.u.i, e, &r)) {
                set_int(out, r);
                return;
            }
        }
        {
            float f = float_pow_int(val_float(a), e);
            if (mp_error) {
                set_none(out);
                return;
            }
            set_float(out, f);
            return;
        }
    }

    case OP_BITAND:
    case OP_BITOR:
    case OP_BITXOR:
    case OP_SHL:
    case OP_SHR: {
        mp_int_t ia, ib;
        if (!is_intlike(a.type) || !is_intlike(b.type)) {
            mp_error_set(msg_bitwise_ints);
            set_none(out);
            return;
        }
        ia = (a).u.i;
        ib = (b).u.i;
        if (op == OP_BITAND) {
            set_int(out, ia & ib);
            return;
        }
        if (op == OP_BITOR) {
            set_int(out, ia | ib);
            return;
        }
        if (op == OP_BITXOR) {
            set_int(out, ia ^ ib);
            return;
        }
        if (ib < 0 || ib > 31) {
            mp_error_set(msg_invalid_shift_count);
            set_none(out);
            return;
        }
        if (op == OP_SHL) {
            set_int(out, (mp_int_t)((mp_uint_t)ia << (mp_uint_t)ib));
        } else {
            set_int(out, ia >> ib);
        }
        return;
    }

    default:
        mp_error_set(msg_unsupported_binary_operator);
        set_none(out);
    }
}

/* ------------------------------------------------------------------------- */
/* Comparison / membership / identity                                        */
/* ------------------------------------------------------------------------- */

static int str_contains(const char *hay, uint16_t hlen,
                        const char *needle, uint16_t nlen)
{
    uint16_t i, j;
    if (nlen == 0u) return 1;
    if (nlen > hlen) return 0;
    for (i = 0; i <= hlen - nlen; i++) {
        for (j = 0; j < nlen && hay[i + j] == needle[j]; j++) {}
        if (j == nlen) return 1;
    }
    return 0;
}

static int contains_value(MpValue container, MpValue item)
{
    if (container.type == MP_BYTES && is_intlike(item.type)) {
        MpStr *s = (MpStr *)container.u.p;
        char b = (char)item.u.i;
        if (item.u.i < 0 || item.u.i > 255) {
            mp_exc_set(MP_EXC_VALUE_ERROR, 0, "byte out of range");
            return 0;
        }
        return str_contains(s->buf, s->len, &b, 1u);
    }
    if ((container.type == MP_STR || container.type == MP_BYTES) &&
        item.type == container.type) {
        MpStr *s = (MpStr *)container.u.p;
        MpStr *n = (MpStr *)item.u.p;
        return str_contains(s->buf, s->len, n->buf, n->len);
    }
    if (container.type == MP_LIST || container.type == MP_TUPLE) {
        mp_int_t len = mp_seq_len(container);
        mp_int_t i;
        for (i = 0; i < len; i++) {
            MpValue v;
            if (!mp_seq_get(container, i, &v)) {
                return 0;
            }
            if (mp_equal(v, item)) {
                relp(&v);
                return 1;
            }
            relp(&v);
        }
        return 0;
    }
    if (container.type == MP_DICT) {
        return mp_dict_get(container, item, NULL);
    }
    if (container.type == MP_RANGE) {
        MpRange *r = (MpRange *)container.u.p;
        mp_int_t x;
        if (!is_intlike(item.type) || r == NULL || r->step == 0) {
            return 0;
        }
        x = (item).u.i;
        if (r->step > 0) {
            if (x < r->start || x >= r->stop) {
                return 0;
            }
        } else if (x > r->start || x <= r->stop) {
            return 0;
        }
        return ((x - r->start) % r->step) == 0;
    }
    mp_error_set(msg_argument_is_not_iterable);
    return 0;
}

static int same_object(MpValue a, MpValue b)
{
    if (a.type != b.type) {
        return 0;
    }
    if (a.type == MP_NONE) {
        return 1;
    }
    if (a.type == MP_FLOAT) {
        return a.u.f == b.u.f;
    }
    if (a.type == MP_BOOL || a.type == MP_INT) {
        return a.u.i == b.u.i;
    }
    return a.u.p == b.u.p;
}

static void compare_op(uint8_t op, MpValue a, MpValue b, MpNode *ctx,
                       MpValue *out)
{
    int res = 0;

    if (op == OP_IN || op == OP_NOT_IN) {
        int found = contains_value(b, a);
        if (mp_error) {
            note_line(ctx ? ctx->line : 0u);
            set_none(out);
            return;
        }
        set_bool(out, op == OP_IN ? found : !found);
        return;
    }
    if (op == OP_IS || op == OP_IS_NOT) {
        int same = same_object(a, b);
        set_bool(out, op == OP_IS ? same : !same);
        return;
    }
    if (mp_compare(a, b, op, &res)) {
        set_bool(out, res);
        return;
    }
    note_line(ctx ? ctx->line : 0u);
    set_none(out);
}

/* ------------------------------------------------------------------------- */
/* Subscript                                                                 */
/* ------------------------------------------------------------------------- */

static void raise_key_error(MpValue key, MpNode *ctx)
{
    MpValue r;
    char buf[96];
    uint16_t i;
    uint16_t j;

    r = mp_to_repr(key);
    i = put_s(buf, 0, "KeyError: ");
    if (!mp_error && r.type == MP_STR && r.u.p != NULL) {
        MpStr *s = (MpStr *)r.u.p;
        for (j = 0; j < s->len && i < 95u; j++) {
            buf[i++] = s->buf[j];
        }
    }
    buf[i] = '\0';
    relp(&r);
    if (!mp_error) {
        mp_error_set(buf);
    }
    note_line(ctx ? ctx->line : 0u);
}

static void do_getitem(MpValue obj, MpValue idx, MpNode *ctx, MpValue *out)
{
    mp_int_t i;

    if (mp_error) {
        set_none(out);
        return;
    }
    if (obj.type == MP_DICT) {
        if (mp_dict_get(obj, idx, out)) {
            return;
        }
        raise_key_error(idx, ctx);
        set_none(out);
        return;
    }
    if (obj.type == MP_LIST || obj.type == MP_TUPLE ||
        obj.type == MP_STR || obj.type == MP_BYTES || obj.type == MP_RANGE) {
        if (!is_intlike(idx.type)) {
            mp_error_set("indices must be integers");
            note_line(ctx ? ctx->line : 0u);
            set_none(out);
            return;
        }
        i = (idx).u.i;
        if (!mp_seq_get(obj, i, out)) {
            mp_error_set("index out of range");
            note_line(ctx ? ctx->line : 0u);
            set_none(out);
        }
        return;
    }
    mp_error_set(msg_object_is_not_subscriptable);
    note_line(ctx ? ctx->line : 0u);
    set_none(out);
}

/* ------------------------------------------------------------------------- */
/* Assignment                                                                */
/* ------------------------------------------------------------------------- */

static int assign_target(MpNode *target, MpValue val)
{
    if (mp_error) {
        return -1;
    }
    if (target == NULL) {
        mp_error_set("invalid assignment target");
        return -1;
    }
    if (target->kind == N_NAME) {
        return var_set(target->name, val);
    }
    if (target->kind == N_SUB) {
        MpValue obj;
        MpValue idx;
        int rc = -1;
        eval_expr(target->a, &obj);
        if (mp_error) {
            relp(&obj);
            return -1;
        }
        eval_expr(target->b, &idx);
        if (mp_error) {
            relp(&obj);
            relp(&idx);
            return -1;
        }
        if (obj.type == MP_LIST) {
            MpList *l = (MpList *)obj.u.p;
            if (!is_intlike(idx.type)) {
                mp_error_set("list indices must be integers");
            } else if (l == NULL) {
                mp_error_set("invalid list");
            } else {
                mp_int_t i = (idx).u.i;
                if (i < 0) i += (mp_int_t)l->len;
                if (i < 0 || i >= (mp_int_t)l->len) {
                    mp_error_set("list assignment index out of range");
                } else {
                    rc = mp_list_set(obj, (uint16_t)i, val);
                }
            }
        } else if (obj.type == MP_DICT) {
            rc = mp_dict_set(obj, idx, val);
        } else {
            mp_error_set("object does not support item assignment");
        }
        note_line(target->line);
        relp(&obj);
        relp(&idx);
        return rc;
    }
    if (target->kind == N_TUPLE || target->kind == N_LIST) {
        mp_int_t n = 0, vlen, i;
        MpNode *p;
        for (p = target->a; p != NULL; p = p->next) {
            n++;
        }
        if (val.type != MP_LIST && val.type != MP_TUPLE) {
            mp_error_set(msg_cannot_unpack_non_sequence);
            return -1;
        }
        vlen = mp_seq_len(val);
        if (vlen != n) {
            mp_error_set("wrong number of values to unpack");
            return -1;
        }
        for (p = target->a, i = 0; p != NULL; p = p->next, i++) {
            MpValue item;
            if (!mp_seq_get(val, i, &item)) {
                mp_error_set(msg_unpack_failed);
                return -1;
            }
            if (assign_target(p, item) != 0) {
                relp(&item);
                return -1;
            }
            relp(&item);
        }
        return 0;
    }
    mp_error_set("invalid assignment target");
    return -1;
}

static int del_target(MpNode *target)
{
    if (mp_error) {
        return -1;
    }
    if (target == NULL) {
        mp_error_set("invalid delete target");
        return -1;
    }
    if (target->kind == N_NAME) {
        return var_del(target->name);
    }
    if (target->kind == N_TUPLE || target->kind == N_LIST) {
        MpNode *p;
        for (p = target->a; p != NULL; p = p->next) {
            if (del_target(p) != 0) {
                return -1;
            }
        }
        return 0;
    }
    if (target->kind == N_SUB) {
        MpValue obj, idx;
        int rc = -1;

        eval_expr(target->a, &obj);
        if (mp_error) {
            relp(&obj);
            return -1;
        }
        eval_expr(target->b, &idx);
        if (mp_error) {
            relp(&obj);
            relp(&idx);
            return -1;
        }
        if (obj.type == MP_LIST) {
            MpList *l = (MpList *)obj.u.p;
            if (!is_intlike(idx.type)) {
                mp_error_set("list indices must be integers");
            } else if (l == NULL) {
                mp_error_set("invalid list");
            } else {
                mp_int_t i = idx.u.i;
                mp_int_t len = (mp_int_t)l->len;
                if (i < 0) {
                    i += len;
                }
                if (i < 0 || i >= len) {
                    mp_error_set("list index out of range");
                } else {
                    MpValue old = l->items[i];
                    mp_int_t k;
                    for (k = i; k + 1 < len; k++) {
                        l->items[k] = l->items[k + 1];
                    }
                    l->len--;
                    mp_release(old);
                    rc = 0;
                }
            }
        } else if (obj.type == MP_DICT) {
            if (mp_dict_del(obj, idx)) {
                rc = 0;
            } else {
                raise_key_error(idx, target);
            }
        } else {
            mp_error_set("object does not support item deletion");
        }
        note_line(target->line);
        relp(&obj);
        relp(&idx);
        return rc;
    }
    if (target->kind == N_ATTR) {
        MpValue obj;

        eval_expr(target->a, &obj);
        if (mp_error) {
            relp(&obj);
            return -1;
        }
        error_name("cannot delete attribute '", target->name, "'");
        note_line(target->line);
        relp(&obj);
        return -1;
    }
    mp_error_set("invalid delete target");
    return -1;
}

/* ------------------------------------------------------------------------- */
/* Calls                                                                     */
/* ------------------------------------------------------------------------- */

static void call_user(MpFunc *fn, const MpCall *call, MpNode *ctx,
                      MpValue *out)
{
    MpNode *def;
    EvalFrame *f;
    uint16_t i, j, k;
    int st, found;
    uint16_t ndefs = 0;
    uint16_t dbase;
    MpNode *dp;
    MpValue dv;

    set_none(out);
    if (fn == NULL || fn->def == NULL || fn->def->kind != N_DEF) {
        mp_error_set("invalid function object");
        return;
    }
    def = fn->def;
    if (g_depth >= MP_MAX_DEPTH) {
        mp_error_set("maximum recursion depth exceeded");
        note_line(ctx ? ctx->line : 0u);
        return;
    }
    if (def->nnames > MP_MAX_LOCALS) {
        mp_error_set("too many parameters");
        return;
    }
    if (call->nargs > def->nnames) {
        error_name("function takes ", "", "");
        return;
    }

    f = &g_frames[g_depth];
    frame_init(f, 1u, def);
    g_depth++;

    for (i = 0; i < call->nargs; i++) {
        f->locals[f->nlocals].name = def->names[i];
        set_ret(&f->locals[f->nlocals].val, &call->args[i]);
        f->nlocals++;
    }

    for (i = 0; i < call->nkw && !mp_error; i++) {
        found = 0;
        for (j = 0; j < def->nnames; j++) {
            if (!str_eq(call->kwnames[i], def->names[j])) {
                continue;
            }
            found = 1;
            if (j < call->nargs ||
                frame_find_local(f, def->names[j]) != NULL) {
                error_name("multiple values for argument '",
                           call->kwnames[i], "'");
                break;
            }
            f->locals[f->nlocals].name = def->names[j];
            set_ret(&f->locals[f->nlocals].val, &call->kwvals[i]);
            f->nlocals++;
            break;
        }
        if (!found && !mp_error) {
            error_name("unexpected keyword argument '", call->kwnames[i], "'");
        }
    }

    for (dp = def->defaults; dp != NULL; dp = dp->next) {
        ndefs++;
    }
    dbase = (uint16_t)(def->nnames - ndefs);
    for (j = 0; j < def->nnames && !mp_error; j++) {
        if (frame_find_local(f, def->names[j]) == NULL) {
            if (j >= dbase) {
                MpNode *dn = def->defaults;
                for (k = dbase; k < j; k++) {
                    dn = dn->next;
                }
                eval_expr(dn, &dv);
                if (mp_error) {
                    relp(&dv);
                    break;
                }
                f->locals[f->nlocals].name = def->names[j];
                f->locals[f->nlocals].val = dv;
                f->nlocals++;
            } else {
                error_name("missing required argument '", def->names[j], "'");
            }
        }
    }

    if (!mp_error) {
        st = exec_list(def->b, f);
        if (st == ST_RETURN) {
            if (f->has_return) {
                *out = f->ret;
                set_none(&f->ret);
                f->has_return = 0;
            }
        } else if (st == ST_BREAK || st == ST_CONTINUE) {
            mp_error_set("break/continue outside loop");
        }
    }

    note_line(ctx ? ctx->line : 0u);
    frame_clear_locals(f);
    g_depth--;
    if (mp_error) {
        relp(out);
        set_none(out);
    }
}

/* Exception classes are represented as strings and recognized as callables
 * here: ValueError("msg") raises a ValueError immediately. */
static int exc_ctor_call(MpValue callee, const MpCall *call, uint16_t line)
{
    uint8_t etype;
    MpStr *cs;
    char buf[96];
    uint16_t pos = 0;
    uint16_t i, j;

    if (callee.type != MP_STR || callee.u.p == NULL) {
        return 0;
    }
    cs = (MpStr *)callee.u.p;
    etype = mp_exc_lookup(cs->buf);
    if (etype == MP_EXC_NONE) {
        return 0;
    }
    for (i = 0; i < call->nargs; i++) {
        MpValue sv;
        MpStr *ss;
        if (i > 0u) {
            if (pos < 95u) buf[pos++] = ',';
            if (pos < 95u) buf[pos++] = ' ';
        }
        sv = mp_to_str(call->args[i]);
        if (mp_error) {
            relp(&sv);
            return 1;
        }
        if (sv.type == MP_STR && sv.u.p != NULL) {
            ss = (MpStr *)sv.u.p;
            for (j = 0; j < ss->len && pos < 95u; j++) {
                buf[pos++] = ss->buf[j];
            }
        }
        relp(&sv);
    }
    buf[pos] = '\0';
    if (pos == 0u) {
        mp_exc_set(etype, line, NULL);
    } else {
        mp_exc_set(etype, line, buf);
    }
    return 1;
}

static void do_call(MpNode *n, MpValue *out)
{
    MpValue callee;
    MpValue args[MP_MAX_ARGS];
    MpValue kwvals[MP_MAX_ARGS];
    const char *kwnames[MP_MAX_ARGS];
    uint16_t nargs = 0, nkw = 0;
    MpNode *arg;
    MpCall call;

    set_none(out);
    eval_expr(n->a, &callee);
    if (mp_error) {
        relp(&callee);
        note_line(n->line);
        return;
    }

    for (arg = n->b; arg != NULL && !mp_error; arg = arg->next) {
        if (arg->kind == N_KWARG) {
            if (nkw >= MP_MAX_ARGS) {
                mp_error_set(msg_too_many_arguments);
                break;
            }
            eval_expr(arg->a, &kwvals[nkw]);
            if (mp_error) {
                nkw++;
                break;
            }
            kwnames[nkw++] = arg->name;
        } else {
            if (nargs >= MP_MAX_ARGS) {
                mp_error_set(msg_too_many_arguments);
                break;
            }
            eval_expr(arg, &args[nargs]);
            if (mp_error) {
                nargs++;
                break;
            }
            nargs++;
        }
    }

    if (!mp_error && nargs + nkw > MP_MAX_ARGS) {
        mp_error_set(msg_too_many_arguments);
    }

    if (!mp_error) {
        call.nargs = nargs;
        call.args = args;
        call.nkw = nkw;
        call.kwnames = kwnames;
        call.kwvals = kwvals;
        call.has_self = 0;
        set_none(&call.self);

        if (exc_ctor_call(callee, &call, n->line)) {
            /* exception constructor raised */
        } else if (callee.type == MP_NATIVE && callee.u.p != NULL) {
            MpNative *nf = (MpNative *)callee.u.p;
            if (nf->fn != NULL) {
                *out = nf->fn(&call);
            } else {
                mp_error_set("invalid native function");
            }
        } else if (callee.type == MP_METHOD && callee.u.p != NULL) {
            MpMethod *m = (MpMethod *)callee.u.p;
            if (m->fn != NULL) {
                call.has_self = 1;
                call.self = m->self;
                *out = m->fn(&call);
            } else {
                mp_error_set("invalid method");
            }
        } else if (callee.type == MP_FUNC && callee.u.p != NULL) {
            call_user((MpFunc *)callee.u.p, &call, n, out);
        } else if (callee.type == MP_MODULE && callee.u.p != NULL &&
                   ((MpModule *)callee.u.p)->ctor != NULL) {
            *out = ((MpModule *)callee.u.p)->ctor(&call);
        } else {
            mp_error_set(msg_object_is_not_callable);
        }
        note_line(n->line);
    }

    rel_vals(args, nargs);
    rel_vals(kwvals, nkw);
    relp(&callee);
}

/* Invoke a zero-argument callable from native code (timer callbacks). */
void mp_call_value(MpValue fn, MpValue *out)
{
    MpCall call;

    if (out == NULL) {
        return;
    }
    set_none(out);
    if (mp_error) {
        return;
    }
    call.nargs = 0;
    call.args = NULL;
    call.nkw = 0;
    call.kwnames = NULL;
    call.kwvals = NULL;
    call.has_self = 0;
    set_none(&call.self);

    if (fn.type == MP_FUNC && fn.u.p != NULL) {
        call_user((MpFunc *)fn.u.p, &call, NULL, out);
    } else if (fn.type == MP_NATIVE && fn.u.p != NULL) {
        MpNative *nf = (MpNative *)fn.u.p;
        if (nf->fn != NULL) {
            *out = nf->fn(&call);
        } else {
            mp_error_set("invalid native function");
        }
    } else if (fn.type == MP_METHOD && fn.u.p != NULL) {
        MpMethod *m = (MpMethod *)fn.u.p;
        call.has_self = 1;
        call.self = m->self;
        if (m->fn != NULL) {
            *out = m->fn(&call);
        } else {
            mp_error_set("invalid method");
        }
    } else if (fn.type == MP_MODULE && fn.u.p != NULL &&
               ((MpModule *)fn.u.p)->ctor != NULL) {
        *out = ((MpModule *)fn.u.p)->ctor(&call);
    } else {
        mp_error_set(msg_object_is_not_callable);
    }
}

/* ------------------------------------------------------------------------- */
/* Slicing                                                                   */
/* ------------------------------------------------------------------------- */

static int slice_bound(MpNode *e, mp_int_t *out, int *present)
{
    MpValue v;
    if (e == NULL) {
        *present = 0;
        return 1;
    }
    eval_expr(e, &v);
    if (mp_error) {
        relp(&v);
        return 0;
    }
    if (!is_intlike(v.type)) {
        relp(&v);
        mp_error_set("slice indices must be integers");
        return 0;
    }
    *out = v.u.i;
    *present = 1;
    relp(&v);
    return 1;
}

static void do_slice(MpValue obj, MpNode *n, MpValue *out)
{
    mp_int_t len;
    mp_int_t start = 0, stop = 0, step = 1;
    mp_int_t count = 0, k, pos;
    int has_start = 0, has_stop = 0, has_step = 0;

    len = mp_seq_len(obj);
    if (len < 0 || !(obj.type == MP_STR || obj.type == MP_LIST ||
                     obj.type == MP_BYTES || obj.type == MP_TUPLE)) {
        mp_error_set(msg_object_is_not_sliceable);
        note_line(n->line);
        set_none(out);
        return;
    }
    if (!slice_bound(n->b, &start, &has_start) ||
        !slice_bound(n->c, &stop, &has_stop) ||
        !slice_bound(n->d, &step, &has_step)) {
        note_line(n->line);
        set_none(out);
        return;
    }
    (void)has_step;
    if (step == 0) {
        mp_error_set("slice step cannot be zero");
        note_line(n->line);
        set_none(out);
        return;
    }
    if (step > 0) {
        if (!has_start) {
            start = 0;
        } else {
            if (start < 0) start += len;
            if (start < 0) start = 0;
            if (start > len) start = len;
        }
        if (!has_stop) {
            stop = len;
        } else {
            if (stop < 0) stop += len;
            if (stop < 0) stop = 0;
            if (stop > len) stop = len;
        }
        count = (start < stop) ? 1 + (stop - start - 1) / step : 0;
    } else {
        if (!has_start) {
            start = len - 1;
        } else {
            if (start < 0) start += len;
            if (start < 0) start = -1;
            if (start >= len) start = len - 1;
        }
        if (!has_stop) {
            stop = -1;
        } else {
            if (stop < 0) stop += len;
            if (stop < 0) stop = -1;
            if (stop >= len) stop = len - 1;
        }
        count = (start > stop) ? 1 + (stop - start + 1) / step : 0;
    }
    if (obj.type == MP_STR || obj.type == MP_BYTES) {
        MpStr *s = (MpStr *)obj.u.p;
        char *buf;
        *out = mp_str_alloc((uint16_t)count);
        if (out->type != MP_STR) return;
        out->type = ((MpStr *)out->u.p)->h.type = obj.type;
        buf = ((MpStr *)out->u.p)->buf;
        for (k = 0, pos = start; k < count; k++, pos = (mp_int_t)((mp_uint_t)pos + (mp_uint_t)step)) {
            buf[k] = s->buf[pos];
        }
        return;
    }
    if (obj.type == MP_LIST) {
        MpValue res = mp_list_new((uint16_t)(count > 0 ? count : 1));
        MpList *l;
        if (res.type != MP_LIST) {
            set_none(out);
            return;
        }
        l = (MpList *)res.u.p;
        for (k = 0, pos = start; k < count; k++, pos = (mp_int_t)((mp_uint_t)pos + (mp_uint_t)step)) {
            MpValue item;
            if (!mp_seq_get(obj, pos, &item)) break;
            l->items[l->len++] = item;
        }
        *out = res;
        return;
    }
    {
        MpValue res = mp_tuple_new((uint16_t)count);
        MpTuple *t;
        if (res.type != MP_TUPLE) {
            set_none(out);
            return;
        }
        t = (MpTuple *)res.u.p;
        for (k = 0, pos = start; k < count; k++, pos = (mp_int_t)((mp_uint_t)pos + (mp_uint_t)step)) {
            MpValue item;
            if (!mp_seq_get(obj, pos, &item)) break;
            t->items[k] = item;
        }
        *out = res;
        return;
    }
}

/* ------------------------------------------------------------------------- */
/* Expression evaluation                                                     */
/* ------------------------------------------------------------------------- */

static void eval_expr_inner(MpNode *n, MpValue *out)
{
    if (mp_error || n == NULL) {
        set_none(out);
        return;
    }

    switch (n->kind) {
    case N_INT:
        set_int(out, n->value.i);
        return;
    case N_FLOAT:
        set_float(out, n->value.f);
        return;
    case N_BOOL:
        set_bool(out, n->value.i != 0);
        return;
    case N_NONE:
        set_none(out);
        return;
    case N_STR:
        *out = mp_str_new(n->value.s, n->slen);
        return;
    case N_BYTES:
        *out = mp_bytes_new(n->value.s, n->slen);
        if (out->type != MP_BYTES && !mp_error) {
            mp_error_set(msg_out_of_memory);
            set_none(out);
        }
        return;

    case N_NAME:
        if (var_get(n->name, out)) {
            return;
        }
        if (!mp_error) {
            error_name("name '", n->name, "' is not defined");
        }
        note_line(n->line);
        set_none(out);
        return;

    case N_LIST: {
        MpValue res;
        MpNode *p;
        res = mp_list_new(4u);
        if (res.type != MP_LIST) {
            set_none(out);
            return;
        }
        for (p = n->a; p != NULL && !mp_error; p = p->next) {
            MpValue item;
            eval_expr(p, &item);
            if (mp_error) {
                relp(&item);
                break;
            }
            if (mp_list_append(res, item) != 0) {
                relp(&item);
                break;
            }
            relp(&item);
        }
        if (mp_error) {
            relp(&res);
            set_none(out);
            return;
        }
        *out = res;
        return;
    }

    case N_TUPLE: {
        MpNode *p;
        MpTuple *t;
        uint16_t count = 0, i = 0;
        MpValue res;
        for (p = n->a; p != NULL; p = p->next) {
            count++;
        }
        res = mp_tuple_new(count);
        if (res.type != MP_TUPLE) {
            set_none(out);
            return;
        }
        t = (MpTuple *)res.u.p;
        for (p = n->a; p != NULL; p = p->next) {
            MpValue item;
            eval_expr(p, &item);
            if (mp_error) {
                relp(&item);
                relp(&res);
                set_none(out);
                return;
            }
            t->items[i++] = item;
        }
        *out = res;
        return;
    }

    case N_DICT: {
        MpValue res;
        MpNode *p;
        res = mp_dict_new();
        if (res.type != MP_DICT) {
            set_none(out);
            return;
        }
        for (p = n->a; p != NULL && p->next != NULL && !mp_error; p = p->next->next) {
            MpNode *kn = p;
            MpNode *vn = p->next;
            MpValue k, v;
            eval_expr(kn, &k);
            if (mp_error) {
                relp(&k);
                break;
            }
            eval_expr(vn, &v);
            if (mp_error) {
                relp(&k);
                relp(&v);
                break;
            }
            if (mp_dict_set(res, k, v) != 0) {
                relp(&k);
                relp(&v);
                break;
            }
            relp(&k);
            relp(&v);
        }
        if (mp_error) {
            relp(&res);
            set_none(out);
            return;
        }
        *out = res;
        return;
    }

    case N_UNARY: {
        MpValue a;
        eval_expr(n->a, &a);
        if (mp_error) {
            relp(&a);
            set_none(out);
            return;
        }
        switch (n->op) {
        case OP_NOT:
            set_bool(out, !mp_truthy(a));
            break;
        case OP_NEG:
            if (is_intlike(a.type)) {
                set_int(out, -(a).u.i);
            } else if (a.type == MP_FLOAT) {
                set_float(out, -a.u.f);
            } else {
                mp_error_set("bad operand type for unary -");
                set_none(out);
            }
            break;
        case OP_POS:
            if (is_intlike(a.type)) {
                set_int(out, (a).u.i);
            } else if (a.type == MP_FLOAT) {
                set_float(out, a.u.f);
            } else {
                mp_error_set("bad operand type for unary +");
                set_none(out);
            }
            break;
        case OP_INVERT:
            if (is_intlike(a.type)) {
                set_int(out, ~(a).u.i);
            } else {
                mp_error_set("bad operand type for unary ~");
                set_none(out);
            }
            break;
        default:
            mp_error_set(msg_unsupported_unary_operator);
            set_none(out);
            break;
        }
        relp(&a);
        note_line(n->line);
        return;
    }

    case N_BINARY: {
        MpValue a, b;
        eval_expr(n->a, &a);
        if (mp_error) {
            relp(&a);
            set_none(out);
            return;
        }
        eval_expr(n->b, &b);
        if (mp_error) {
            relp(&a);
            relp(&b);
            set_none(out);
            return;
        }
        binary_op(n->op, a, b, out);
        relp(&a);
        relp(&b);
        note_line(n->line);
        return;
    }

    case N_BOOLOP: {
        MpValue left;
        eval_expr(n->a, &left);
        if (mp_error) {
            relp(&left);
            set_none(out);
            return;
        }
        if (mp_truthy(left) == (n->op == OP_OR)) {
            *out = left;
            return;
        }
        relp(&left);
        eval_expr(n->b, out);
        return;
    }

    case N_COMPARE: {
        MpValue a, b;
        eval_expr(n->a, &a);
        if (mp_error) {
            relp(&a);
            set_none(out);
            return;
        }
        eval_expr(n->b, &b);
        if (mp_error) {
            relp(&a);
            relp(&b);
            set_none(out);
            return;
        }
        compare_op(n->op, a, b, n, out);
        relp(&a);
        relp(&b);
        return;
    }

    case N_TERNARY: {
        MpValue cond;
        int t;
        eval_expr(n->a, &cond);
        if (mp_error) {
            relp(&cond);
            set_none(out);
            return;
        }
        t = mp_truthy(cond);
        relp(&cond);
        eval_expr(t ? n->b : n->c, out);
        return;
    }

    case N_ATTR: {
        MpValue obj;
        eval_expr(n->a, &obj);
        if (mp_error) {
            relp(&obj);
            set_none(out);
            return;
        }
        do_getattr(obj, n->name, n, out);
        relp(&obj);
        return;
    }

    case N_SUB: {
        MpValue obj, idx;
        eval_expr(n->a, &obj);
        if (mp_error) {
            relp(&obj);
            set_none(out);
            return;
        }
        eval_expr(n->b, &idx);
        if (mp_error) {
            relp(&obj);
            relp(&idx);
            set_none(out);
            return;
        }
        do_getitem(obj, idx, n, out);
        relp(&obj);
        relp(&idx);
        return;
    }

    case N_SLICE: {
        MpValue obj;
        eval_expr(n->a, &obj);
        if (mp_error) {
            relp(&obj);
            set_none(out);
            return;
        }
        do_slice(obj, n, out);
        relp(&obj);
        return;
    }

    case N_CALL:
        do_call(n, out);
        return;

    case N_ASSIGN: {
        MpValue val, old;
        MpNode *t = n->a;
        eval_expr(n->b, &val);
        if (mp_error) {
            relp(&val);
            set_none(out);
            return;
        }
        if (n->op == 0) {
            if (assign_target(t, val) != 0) {
                relp(&val);
                set_none(out);
                return;
            }
            note_line(n->line);
            *out = val;
            return;
        }
        if (t == NULL) {
            mp_error_set("invalid assignment target");
            relp(&val);
            set_none(out);
            return;
        }
        if (t->kind == N_NAME) {
            if (!var_get(t->name, &old)) {
                error_name("name '", t->name, "' is not defined");
                relp(&val);
                set_none(out);
                return;
            }
        } else if (t->kind == N_SUB) {
            MpValue obj, idx;
            eval_expr(t->a, &obj);
            if (mp_error) {
                relp(&obj);
                relp(&val);
                set_none(out);
                return;
            }
            eval_expr(t->b, &idx);
            if (mp_error) {
                relp(&obj);
                relp(&idx);
                relp(&val);
                set_none(out);
                return;
            }
            do_getitem(obj, idx, t, &old);
            relp(&obj);
            relp(&idx);
            if (mp_error) {
                relp(&val);
                set_none(out);
                return;
            }
        } else {
            mp_error_set("invalid augmented assignment target");
            relp(&val);
            set_none(out);
            return;
        }
        {
            MpValue res;
            binary_op(n->op, old, val, &res);
            relp(&old);
            relp(&val);
            if (mp_error) {
                set_none(out);
                return;
            }
            if (assign_target(t, res) != 0) {
                relp(&res);
                set_none(out);
                return;
            }
            note_line(n->line);
            *out = res;
        }
        return;
    }

    default:
        mp_error_set("unsupported expression");
        note_line(n->line);
        set_none(out);
        return;
    }
}

static void eval_expr(MpNode *n, MpValue *out)
{
    if (mp_error || n == NULL) {
        set_none(out);
        return;
    }
    if (g_expr_depth >= MAX_EXPR_DEPTH) {
        mp_error_set("expression too deeply nested");
        set_none(out);
        return;
    }
    g_expr_depth++;
    eval_expr_inner(n, out);
    g_expr_depth--;
    if (mp_error) {
        note_line(n->line);
    }
}

/* ------------------------------------------------------------------------- */
/* Statement execution                                                       */
/* ------------------------------------------------------------------------- */

static int exc_matches(MpValue spec, uint8_t exc_type)
{
    if (spec.type == MP_TUPLE || spec.type == MP_LIST) {
        mp_int_t len = mp_seq_len(spec);
        mp_int_t i;
        for (i = 0; i < len; i++) {
            MpValue item;
            int m;
            if (!mp_seq_get(spec, i, &item)) {
                continue;
            }
            m = exc_matches(item, exc_type);
            relp(&item);
            if (m) {
                return 1;
            }
        }
        return 0;
    }
    if (spec.type == MP_STR && spec.u.p != NULL) {
        MpStr *s = (MpStr *)spec.u.p;
        if (str_eq(s->buf, "BaseException")) {
            return 1;
        }
        if (str_eq(s->buf, "Exception")) {
            return exc_type != MP_EXC_KEYBOARD_INTERRUPT;
        }
        if (str_eq(s->buf, "OSError") || str_eq(s->buf, "IOError")) {
            return exc_type == MP_EXC_OS_ERROR;
        }
        if (exc_type == MP_EXC_OS_ERROR) {
            return 0;
        }
        if (str_eq(s->buf, mp_exc_name(exc_type))) {
            return 1;
        }
        return 0;
    }
    return 0;
}

static int exec_try(MpNode *n, EvalFrame *f)
{
    int st;
    int pending;
    int matched;
    int aborted;
    ExcSnap pend;
    ExcSnap saved_h;
    uint8_t saved_h_active;
    int have_saved_h;
    MpNode *h;

    pend.type = MP_EXC_NONE;
    pend.line = 0;
    pend.msg[0] = '\0';
    saved_h.type = MP_EXC_NONE;
    saved_h.line = 0;
    saved_h.msg[0] = '\0';
    saved_h_active = 0;
    have_saved_h = 0;
    pending = 0;

    st = exec_list(n->a, f);
    if (st == ST_ERR || mp_error) {
        exc_snapshot(&pend);
        mp_error_clear();
        pending = 1;
        st = ST_ERR;
    }

    if (pending) {
        matched = 0;
        aborted = 0;
        for (h = n->b; h != NULL; h = h->next) {
            if (h->a == NULL) {
                matched = 1;
            } else {
                MpValue spec;
                eval_expr(h->a, &spec);
                if (mp_error) {
                    relp(&spec);
                    exc_snapshot(&pend);
                    mp_error_clear();
                    pending = 1;
                    st = ST_ERR;
                    aborted = 1;
                    matched = 0;
                    break;
                }
                if (exc_matches(spec, pend.type)) {
                    matched = 1;
                }
                relp(&spec);
            }
            if (matched) {
                have_saved_h = 1;
                saved_h_active = g_handled_active;
                saved_h.type = g_handled_type;
                saved_h.line = g_handled_line;
                snap_copy_msg(saved_h.msg, g_handled_msg);

                g_handled_active = 1;
                g_handled_type = pend.type;
                g_handled_line = pend.line;
                snap_copy_msg(g_handled_msg, pend.msg);

                if (h->name != NULL) {
                    const char *txt;
                    MpValue ev;
                    txt = mp_exc_value_of(pend.type, pend.msg);
                    ev = mp_str_cstr(txt);
                    if (ev.type != MP_STR) {
                        relp(&ev);
                        exc_snapshot(&pend);
                        mp_error_clear();
                        pending = 1;
                        st = ST_ERR;
                        aborted = 1;
                        break;
                    }
                    if (pend.type == MP_EXC_OS_ERROR) {
                        ev.type = MP_OSERROR;
                        if (ev.u.p != NULL) {
                            ((MpObj *)ev.u.p)->type = MP_OSERROR;
                        }
                    }
                    if (var_set(h->name, ev) != 0) {
                        relp(&ev);
                        exc_snapshot(&pend);
                        mp_error_clear();
                        pending = 1;
                        st = ST_ERR;
                        aborted = 1;
                        break;
                    }
                    relp(&ev);
                }
                st = exec_list(h->b, f);
                if (st == ST_ERR || mp_error) {
                    exc_snapshot(&pend);
                    mp_error_clear();
                    pending = 1;
                    st = ST_ERR;
                } else {
                    pending = 0;
                }
                break;
            }
        }
        if (!matched && !aborted) {
            st = ST_ERR;
            pending = 1;
        }
    } else if (n->c != NULL && st == ST_OK) {
        st = exec_list(n->c, f);
        if (st == ST_ERR || mp_error) {
            exc_snapshot(&pend);
            mp_error_clear();
            pending = 1;
            st = ST_ERR;
        } else {
            pending = 0;
        }
    }

    if (n->d != NULL) {
        ExcSnap hcur;
        uint8_t hcur_active;
        int override_h;
        int fst;

        hcur.type = MP_EXC_NONE;
        hcur.line = 0;
        hcur.msg[0] = '\0';
        hcur_active = 0;
        override_h = 0;
        if (pending) {
            override_h = 1;
            hcur_active = g_handled_active;
            hcur.type = g_handled_type;
            hcur.line = g_handled_line;
            snap_copy_msg(hcur.msg, g_handled_msg);
            g_handled_active = 1;
            g_handled_type = pend.type;
            g_handled_line = pend.line;
            snap_copy_msg(g_handled_msg, pend.msg);
        }
        fst = exec_list(n->d, f);
        if (fst == ST_ERR || mp_error) {
            st = ST_ERR;
            pending = 0;
        } else if (fst == ST_RETURN || fst == ST_BREAK || fst == ST_CONTINUE) {
            st = fst;
            pending = 0;
            mp_error_clear();
        }
        if (override_h) {
            g_handled_active = hcur_active;
            g_handled_type = hcur.type;
            g_handled_line = hcur.line;
            snap_copy_msg(g_handled_msg, hcur.msg);
        }
    }

    if (pending) {
        exc_restore_snap(&pend);
        st = ST_ERR;
    }
    if (have_saved_h) {
        g_handled_active = saved_h_active;
        g_handled_type = saved_h.type;
        g_handled_line = saved_h.line;
        snap_copy_msg(g_handled_msg, saved_h.msg);
    }
    if (st == ST_ERR && !mp_error) {
        mp_error_set("error");
    }
    return st;
}

static int exec_stmt(MpNode *n, EvalFrame *f)
{
    int st;

    if (mp_error) {
        return ST_ERR;
    }
    if (n == NULL) {
        return ST_OK;
    }
    if (check_interrupt(n->line)) {
        return ST_ERR;
    }

    if (is_expr_kind(n->kind) || n->kind == N_ASSIGN) {
        MpValue v;
        eval_expr(n, &v);
        relp(&v);
        return mp_error ? ST_ERR : ST_OK;
    }

    switch (n->kind) {
    case N_TRY:
        return exec_try(n, f);

    case N_WITH: {
        MpValue mgr;
        eval_expr(n->a, &mgr);
        st = ST_ERR;
#if MP_ENABLE_VFS
        if (!mp_error && mgr.type == MP_FILE) {
            if (!mp_file_enter(mgr) && (!n->name || var_set(n->name, mgr) == 0))
                st = exec_list(n->b, f);
            /* Writes are synchronous. Close only releases the slot and
             * cannot overwrite a pending exception or control transfer. */
            mp_file_close(mgr);
        } else
#endif
        if (!mp_error) {
            mp_exc_set(MP_EXC_TYPE_ERROR, n->line, "object is not a context manager");
        }
        if (mp_error) note_line(n->line);
        relp(&mgr);
        return mp_error ? ST_ERR : st;
    }

    case N_RAISE: {
        MpValue ev;

        if (n->a == NULL) {
            if (g_handled_active) {
                mp_exc_restore(g_handled_type, g_handled_line, g_handled_msg);
            } else {
                mp_exc_set(MP_EXC_RUNTIME_ERROR, n->line,
                           "No active exception to reraise");
            }
            note_line(n->line);
            return ST_ERR;
        }
        eval_expr(n->a, &ev);
        if (mp_error) {
            relp(&ev);
            return ST_ERR;
        }
        if (ev.type == MP_OSERROR) {
            mp_exc_set(MP_EXC_OS_ERROR, n->line, ((MpStr *)ev.u.p)->buf);
            relp(&ev);
        } else if (ev.type == MP_STR && ev.u.p != NULL) {
            MpStr *s = (MpStr *)ev.u.p;
            uint8_t et = mp_exc_lookup(s->buf);
            if (et != MP_EXC_NONE && n->a->kind != N_STR) {
                relp(&ev);
                mp_exc_set(et, n->line, NULL);
            } else {
                mp_exc_set(MP_EXC_RUNTIME_ERROR, n->line, s->buf);
                relp(&ev);
            }
        } else {
            relp(&ev);
            mp_exc_set(MP_EXC_TYPE_ERROR, n->line,
                       "exceptions must derive from BaseException");
        }
        note_line(n->line);
        return ST_ERR;
    }

    case N_ASSERT: {
        MpValue cond;
        int t;

        eval_expr(n->a, &cond);
        if (mp_error) {
            relp(&cond);
            return ST_ERR;
        }
        t = mp_truthy(cond);
        relp(&cond);
        if (t) {
            return ST_OK;
        }
        if (n->b != NULL) {
            char buf[96];
            uint16_t i, j;
            MpValue msgv, sv;
            MpStr *s;

            eval_expr(n->b, &msgv);
            if (mp_error) {
                relp(&msgv);
                return ST_ERR;
            }
            sv = mp_to_str(msgv);
            relp(&msgv);
            if (mp_error) {
                relp(&sv);
                return ST_ERR;
            }
            i = 0;
            if (sv.type == MP_STR && sv.u.p != NULL) {
                s = (MpStr *)sv.u.p;
                for (j = 0; j < s->len && i < 95u; j++) {
                    buf[i++] = s->buf[j];
                }
            }
            buf[i] = '\0';
            relp(&sv);
            mp_exc_set(MP_EXC_ASSERTION_ERROR, n->line, buf);
        } else {
            mp_exc_set(MP_EXC_ASSERTION_ERROR, n->line, NULL);
        }
        note_line(n->line);
        return ST_ERR;
    }

    case N_DEL:
        if (del_target(n->a) != 0) {
            note_line(n->line);
            return ST_ERR;
        }
        return ST_OK;

    case N_IF: {
        MpValue cond;
        int t;
        eval_expr(n->a, &cond);
        if (mp_error) {
            relp(&cond);
            return ST_ERR;
        }
        t = mp_truthy(cond);
        relp(&cond);
        if (t) {
            return exec_list(n->b, f);
        }
        if (n->c != NULL) {
            if (n->c->kind == N_IF) {
                return exec_stmt(n->c, f);
            }
            return exec_list(n->c, f);
        }
        return ST_OK;
    }

    case N_WHILE:
        for (;;) {
            MpValue cond;
            int t;
            if (check_interrupt(n->line)) {
                return ST_ERR;
            }
            eval_expr(n->a, &cond);
            if (mp_error) {
                relp(&cond);
                return ST_ERR;
            }
            t = mp_truthy(cond);
            relp(&cond);
            if (!t) {
                break;
            }
            f->loop_depth++;
            st = exec_list(n->b, f);
            f->loop_depth--;
            if (st == ST_BREAK) {
                break;
            }
            if (st == ST_CONTINUE) {
                continue;
            }
            if (st != ST_OK) {
                return st;
            }
        }
        return ST_OK;

    case N_FOR: {
        MpValue iterable;
        mp_int_t len, i;
        eval_expr(n->a, &iterable);
        if (mp_error) {
            relp(&iterable);
            return ST_ERR;
        }
        len = mp_seq_len(iterable);
        if (len < 0 && iterable.type != MP_FILE) {
            relp(&iterable);
            mp_error_set(msg_object_is_not_iterable);
            note_line(n->line);
            return ST_ERR;
        }
        st = ST_OK;
        for (i = 0; i < len || iterable.type == MP_FILE; i++) {
            MpValue item;
            if (check_interrupt(n->line)) {
                st = ST_ERR;
                break;
            }
#if MP_ENABLE_VFS
            if (iterable.type == MP_FILE) {
                item = mp_file_next(iterable);
                if (mp_error) {
                    note_line(n->line);
                    relp(&item);
                    st = ST_ERR;
                    break;
                }
                if (item.type == MP_NONE) break;
            } else
#endif
            if (!mp_seq_get(iterable, i, &item)) {
                mp_error_set("iteration failed");
                note_line(n->line);
                st = ST_ERR;
                break;
            }
            if (n->d != NULL) {
                if (assign_target(n->d, item) != 0) {
                    note_line(n->line);
                    relp(&item);
                    st = ST_ERR;
                    break;
                }
            } else if (var_set(n->name, item) != 0) {
                note_line(n->line);
                relp(&item);
                st = ST_ERR;
                break;
            }
            relp(&item);
            f->loop_depth++;
            st = exec_list(n->b, f);
            f->loop_depth--;
            if (st == ST_BREAK) {
                st = ST_OK;
                break;
            }
            if (st == ST_CONTINUE) {
                st = ST_OK;
                continue;
            }
            if (st != ST_OK) {
                break;
            }
        }
        relp(&iterable);
        return st;
    }

    case N_BREAK:
    case N_CONTINUE:
        if (f->loop_depth == 0u) {
            mp_error_set(n->kind == N_BREAK ? "break outside loop"
                                            : "continue outside loop");
            note_line(n->line);
            return ST_ERR;
        }
        return n->kind == N_BREAK ? ST_BREAK : ST_CONTINUE;

    case N_PASS:
        return ST_OK;

    case N_RETURN: {
        MpValue v;
        if (!f->is_fn) {
            mp_error_set("return outside function");
            note_line(n->line);
            return ST_ERR;
        }
        if (n->a != NULL) {
            eval_expr(n->a, &v);
            if (mp_error) {
                relp(&v);
                return ST_ERR;
            }
        } else {
            set_none(&v);
        }
        relp(&f->ret);
        f->ret = v;
        f->has_return = 1;
        return ST_RETURN;
    }

    case N_DEF: {
        MpValue fv;
        int rc;
        fv = mp_func_new(n);
        rc = mp_error ? -1 : var_set(n->name, fv);
        relp(&fv);
        return rc != 0 ? ST_ERR : ST_OK;
    }

    case N_GLOBAL: {
        uint16_t i;
        for (i = 0; i < n->nnames; i++) {
            frame_declare_global(f, n->names[i]);
            if (mp_error) {
                return ST_ERR;
            }
        }
        return ST_OK;
    }

    case N_IMPORT: {
        MpValue mod;
        const char *bind = (n->as_names != NULL && n->as_names[0] != NULL)
                               ? n->as_names[0]
                               : n->name;
        if (mp_import_module(n->name, &mod) != 0) {
            note_line(n->line);
            return ST_ERR;
        }
        if (var_set(bind, mod) != 0) {
            relp(&mod);
            return ST_ERR;
        }
        relp(&mod);
        return ST_OK;
    }

    case N_FROM_IMPORT: {
        MpValue mod;
        uint16_t i;
        if (mp_import_module(n->name, &mod) != 0) {
            note_line(n->line);
            return ST_ERR;
        }
        for (i = 0; i < n->nnames; i++) {
            MpValue v;
            const char *bind;
            do_getattr(mod, n->names[i], n, &v);
            if (mp_error) {
                relp(&v);
                relp(&mod);
                return ST_ERR;
            }
            bind = (n->as_names != NULL && n->as_names[i] != NULL)
                       ? n->as_names[i]
                       : n->names[i];
            if (var_set(bind, v) != 0) {
                relp(&v);
                relp(&mod);
                return ST_ERR;
            }
            relp(&v);
        }
        relp(&mod);
        return ST_OK;
    }

    default:
        mp_error_set("unsupported statement");
        note_line(n->line);
        return ST_ERR;
    }
}

static int exec_list(MpNode *s, EvalFrame *f)
{
    while (s != NULL) {
        int st;
        if (check_interrupt(s->line)) {
            return ST_ERR;
        }
        st = exec_stmt(s, f);
        if (st != ST_OK) {
            if (mp_error) {
                note_line(s->line);
            }
            return st;
        }
        s = s->next;
    }
    return ST_OK;
}

/* ------------------------------------------------------------------------- */
/* Entry points                                                              */
/* ------------------------------------------------------------------------- */

static void push_temp_module_frame(EvalFrame **out)
{
    EvalFrame *f = &g_frames[g_depth];
    frame_init(f, 0u, NULL);
    g_depth++;
    *out = f;
}

static void pop_temp_module_frame(EvalFrame *f)
{
    frame_clear_locals(f);
    g_depth--;
}

static int parse_to_error_and_check(const char *src, MpNode **out)
{
    MpNode *prog;

    *out = NULL;
    if (mp_error) {
        return -1;
    }
    mp_parse_error[0] = '\0';
    mp_parse_errline = 0;
    prog = mp_parse(src);
    if (prog == NULL && mp_parse_error[0] != '\0') {
        mp_error_line = mp_parse_errline;
        mp_error_set2("syntax error: ", mp_parse_error);
        return -1;
    }
    *out = prog;
    return 0;
}

int mp_exec_program(MpNode *prog)
{
    EvalFrame *f;
    int st;

    if (mp_error) {
        return -1;
    }
    if (prog == NULL) {
        return 0;
    }
    if (g_depth >= MP_MAX_DEPTH) {
        mp_error_set("maximum recursion depth exceeded");
        return -1;
    }
    push_temp_module_frame(&f);
    st = exec_list(prog, f);
    pop_temp_module_frame(f);
    if (st == ST_ERR) {
        return -1;
    }
    if (st == ST_BREAK || st == ST_CONTINUE) {
        mp_error_set("break/continue outside loop");
        return -1;
    }
    if (st == ST_RETURN) {
        mp_error_set("return outside function");
        return -1;
    }
    return mp_error ? -1 : 0;
}

enum { RUN_EXEC, RUN_EVAL, RUN_REPL };

/* Nested eval/exec must not reclaim the AST of an active caller. */
static MpValue run_source(const char *src, uint8_t mode)
{
    uint32_t mark = mp_arena_mark();
    MpNode *prog;
    EvalFrame *f;
    MpValue res;

    set_none(&res);
    if (src == NULL) {
        mp_error_set("null source");
    } else if (parse_to_error_and_check(src, &prog) == 0) {
        if (mode != RUN_EXEC && prog != NULL && prog->next == NULL &&
            is_expr_kind(prog->kind)) {
            if (g_depth >= MP_MAX_DEPTH) {
                mp_error_set("maximum recursion depth exceeded");
            } else {
                push_temp_module_frame(&f);
                eval_expr(prog, &res);
                pop_temp_module_frame(f);
                if (mp_error) {
                    relp(&res);
                    set_none(&res);
                }
            }
        } else if (mode == RUN_EVAL) {
            mp_error_set("eval() expects a single expression");
            if (prog != NULL) mp_error_line = prog->line;
        } else {
            mp_exec_program(prog);
        }
    }
    mp_arena_rewind(mark);
    return res;
}

int mp_exec_source(const char *src)
{
    run_source(src, RUN_EXEC);
    return mp_error ? -1 : 0;
}

MpValue mp_eval_source(const char *src)
{
    return run_source(src, RUN_EVAL);
}

MpValue mp_repl_source(const char *src)
{
    return run_source(src, RUN_REPL);
}

void mp_init(void)
{
    mp_heap_init();
    mp_arena_reset();
#if MP_ENABLE_VFS
    mp_vfs_reset();
#endif
    mp_globals_init();
    mp_builtins_init();
    mp_error_clear();
    mp_parse_error[0] = '\0';
    mp_parse_errline = 0;
    mp_interrupt = 0;
    g_expr_depth = 0;
    g_depth = 1;
    g_handled_active = 0;
    g_handled_type = MP_EXC_NONE;
    g_handled_line = 0;
    g_handled_msg[0] = '\0';
    frame_init(&g_frames[0], 0u, NULL);
}

void mp_soft_reset(void)
{
    /* Stop timers and drop callback references before the heap is reset. */
    mp_machine_soft_reset();
    mp_globals_clear();
    mp_init();
}
