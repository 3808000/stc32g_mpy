/*
 * Compact runtime object system: refcounted heap objects, generic helpers,
 * formatting and the global variable table.
 */
#include "mpy.h"
#include "mp_ast.h"
#include "mp_obj_internal.h"
#if MP_ENABLE_VFS
#include "mp_vfs.h"
#endif

#if defined(__SDCC) && defined(__SDCC_mcs251)
#define MPX __xdata
#else
#define MPX
#endif

/* ------------------------------------------------------------------------- */
/* Helpers                                                                   */
/* ------------------------------------------------------------------------- */
static uint16_t s_len(const char *s)
{
    uint16_t n = 0;
    if (s != NULL) {
        while (s[n] != '\0') {
            n++;
        }
    }
    return n;
}

static int s_eq(const char *a, const char *b)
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

static int str_cmp(MPX MpStr *a, MPX MpStr *b)
{
    uint16_t alen = a->len;
    uint16_t blen = b->len;
    uint16_t n = alen < blen ? alen : blen;
    uint16_t i;

    for (i = 0; i < n; i++) {
        uint8_t ca = (uint8_t)a->buf[i];
        uint8_t cb = (uint8_t)b->buf[i];
        if (ca != cb) {
            return ca < cb ? -1 : 1;
        }
    }
    if (alen == blen) {
        return 0;
    }
    return alen < blen ? -1 : 1;
}

static char *dup_cstr(const char *s)
{
    uint16_t n;
    uint16_t i;
    char *d;
    MPX char *dx;

    if (s == NULL) {
        return NULL;
    }
    n = s_len(s);
    d = (char *)mp_alloc((uint32_t)n + 1u);
    if (d == NULL) {
        return NULL;
    }
    dx = (MPX char *)d;
    for (i = 0; i < n; i++) {
        dx[i] = s[i];
    }
    dx[n] = '\0';
    return d;
}

static MPX MpObj *new_obj(uint8_t type, uint32_t size)
{
    MPX MpObj *h = (MPX MpObj *)mp_alloc(size);
    if (h == NULL) {
        mp_error_set(msg_out_of_memory);
        return NULL;
    }
    h->ref = 1;
    h->type = type;
    return h;
}

static void set_none(MpValue *v)
{
    v->type = MP_NONE;
}

static void retain_p(MPX MpObj *h)
{
    if (h != NULL && h->ref != 0u && h->ref < 0xFFFEu) {
        h->ref++;
    }
}

static void release_p(MPX MpObj *h) MP_REENTRANT
{
    uint8_t ht;
    uint16_t i;
    uint16_t ref;

    if (h == NULL) {
        return;
    }
    ref = h->ref;
    if (ref == 0xFFFFu || ref == 0u) {
        return;
    }
    ref--;
    h->ref = ref;
    if (ref != 0u) {
        return;
    }
    ht = h->type;
    switch (ht) {
    case MP_LIST:
    case MP_TUPLE: {
        MPX MpValue *it;
        uint16_t n;
        if (ht == MP_LIST) {
            MPX MpList *l = (MPX MpList *)h;
            n = l->len;
            it = (MPX MpValue *)l->items;
        } else {
            MPX MpTuple *t = (MPX MpTuple *)h;
            n = t->len;
            it = t->items;
        }
        for (i = 0; i < n; i++) {
            if (it[i].type >= MP_STR) {
                release_p((MPX MpObj *)it[i].u.p);
            }
        }
        if (ht == MP_LIST) {
            mp_free(((MPX MpList *)h)->items);
        }
        break;
    }
    case MP_DICT: {
        MPX MpDict *d = (MPX MpDict *)h;
        MPX MpDictEnt *es = (MPX MpDictEnt *)d->ents;
        uint16_t n = d->len;
        uint16_t j;
        for (j = 0; j < n; j++) {
            if (es[j].key.type >= MP_STR) {
                release_p((MPX MpObj *)es[j].key.u.p);
            }
            if (es[j].val.type >= MP_STR) {
                release_p((MPX MpObj *)es[j].val.u.p);
            }
        }
        mp_free(d->ents);
        break;
    }
    case MP_METHOD: {
        MPX MpMethod *m = (MPX MpMethod *)h;
        if (m->self.type >= MP_STR) {
            release_p((MPX MpObj *)m->self.u.p);
        }
        break;
    }
    case MP_FILE:
#if MP_ENABLE_VFS
        mp_file_release((void *)h);
#endif
        break;
    default:
        break;
    }
    mp_free(h);
}

/* 0 = finite, 1 = +inf, 2 = -inf, 3 = nan */
uint8_t mp_float_class(float f)
{
    union {
        float    f;
        uint32_t u;
    } x;
    x.f = f;
    if ((x.u & 0x7F800000u) != 0x7F800000u) {
        return 0u;
    }
    if ((x.u & 0x007FFFFFu) != 0u) {
        return 3u;
    }
    return (x.u & 0x80000000u) ? 2u : 1u;
}

static mp_int_t num_i(const MpValue *v)
{
    return v->u.i;
}

static float num_f(const MpValue *v)
{
    return v->type == MP_FLOAT ? v->u.f : (float)v->u.i;
}

static int dec_val(char c)
{
    uint8_t d = (uint8_t)c - '0';
    return d <= 9u ? (int)d : -1;
}

static int ws_val(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' ||
           c == '\v' || c == '\f';
}

/* ------------------------------------------------------------------------- */
/* Scalars / refcounting                                                     */
/* ------------------------------------------------------------------------- */
MpValue mp_none(void)
{
    MpValue v;
    v.type = MP_NONE;
    v.u.i = 0;
    return v;
}

MpValue mp_bool(int b)
{
    MpValue v;
    v.type = MP_BOOL;
    v.u.i = b ? 1 : 0;
    return v;
}

MpValue mp_int(mp_int_t i)
{
    MpValue v;
    v.type = MP_INT;
    v.u.i = i;
    return v;
}

MpValue mp_float(float f)
{
    MpValue v;
    v.type = MP_FLOAT;
    v.u.f = f;
    return v;
}

MpValue mp_retain(MpValue v)
{
    if (v.type >= MP_STR) {
        retain_p((MPX MpObj *)v.u.p);
    }
    return v;
}

void mp_release(MpValue v)
{
    if (v.type >= MP_STR) {
        release_p((MPX MpObj *)v.u.p);
    }
}

/* ------------------------------------------------------------------------- */
/* Strings / lists / tuples                                                  */
/* ------------------------------------------------------------------------- */
MpValue mp_str_alloc(uint16_t len)
{
    MPX MpStr *o = (MPX MpStr *)new_obj(MP_STR, (uint32_t)sizeof(MpStr) + len);
    MpValue v;
    if (o == NULL) return mp_none();
    o->len = len;
    o->buf[len] = '\0';
    v.type = MP_STR;
    v.u.p = o;
    return v;
}

MpValue mp_str_new(const char *s, uint16_t len)
{
    MpValue v = mp_str_alloc(s == NULL ? 0u : len);
    uint16_t i;
    if (v.type == MP_STR && s != NULL) {
        MPX MpStr *o = (MPX MpStr *)v.u.p;
        for (i = 0; i < len; i++) o->buf[i] = s[i];
    }
    return v;
}

MpValue mp_str_cstr(const char *s)
{
    return mp_str_new(s, s_len(s));
}

MpValue mp_bytes_new(const char *s, uint16_t len)
{
    MPX MpStr *o = (MPX MpStr *)new_obj(MP_BYTES,
                                        (uint32_t)sizeof(MpStr) + len);
    MpValue v;
    uint16_t i;
    if (o == NULL) return mp_none();
    o->len = len;
    o->buf[len] = '\0';
    if (s != NULL) {
        for (i = 0; i < len; i++) o->buf[i] = s[i];
    }
    v.type = MP_BYTES;
    v.u.p = o;
    return v;
}

MpValue mp_list_new(uint16_t cap)
{
    MPX MpList *l;
    MPX MpValue *items;
    MpValue v;

    if (cap < 4u) {
        cap = 4u;
    }
    l = (MPX MpList *)new_obj(MP_LIST, (uint32_t)sizeof(MpList));
    if (l == NULL) {
        return mp_none();
    }
    items = (MPX MpValue *)mp_alloc((uint32_t)cap *
                                    (uint32_t)sizeof(MpValue));
    if (items == NULL) {
        mp_free(l);
        mp_error_set(msg_out_of_memory);
        return mp_none();
    }
    l->len = 0;
    l->cap = cap;
    l->items = items;
    v.type = MP_LIST;
    v.u.p = l;
    return v;
}

static int list_grow(MPX MpList *l)
{
    uint16_t nc = (uint16_t)(l->cap * 2u);
    MPX MpValue *old = (MPX MpValue *)l->items;
    MPX MpValue *items;
    uint16_t i;

    if (nc <= l->cap) {
        mp_error_set("list too large");
        return -1;
    }
    items = (MPX MpValue *)mp_alloc((uint32_t)nc *
                                    (uint32_t)sizeof(MpValue));
    if (items == NULL) {
        mp_error_set(msg_out_of_memory);
        return -1;
    }
    for (i = 0; i < l->len; i++) {
        items[i] = old[i];
    }
    mp_free(l->items);
    l->items = items;
    l->cap = nc;
    return 0;
}

int mp_list_append(MpValue list, MpValue item)
{
    MPX MpList *l;
    MPX MpValue *it;
    void *p = list.u.p;

    if (list.type != MP_LIST || p == NULL) {
        mp_error_set("expected list");
        return -1;
    }
    l = (MPX MpList *)p;
    if (l->len == l->cap && list_grow(l) != 0) {
        return -1;
    }
    if (item.type >= MP_STR) {
        retain_p((MPX MpObj *)item.u.p);
    }
    it = (MPX MpValue *)l->items;
    it[l->len] = item;
    l->len++;
    return 0;
}

int mp_list_set(MpValue list, uint16_t idx, MpValue item)
{
    MPX MpList *l;
    MPX MpValue *it;
    void *p = list.u.p;

    if (list.type != MP_LIST || p == NULL) {
        mp_error_set("expected list");
        return -1;
    }
    l = (MPX MpList *)p;
    if (idx >= l->len) {
        mp_error_set("index out of range");
        return -1;
    }
    it = (MPX MpValue *)l->items;
    if (item.type >= MP_STR) {
        retain_p((MPX MpObj *)item.u.p);
    }
    if (it[idx].type >= MP_STR) {
        release_p((MPX MpObj *)it[idx].u.p);
    }
    it[idx] = item;
    return 0;
}

MpValue mp_tuple_new(uint16_t len)
{
    MPX MpTuple *t;
    MpValue v;
    uint32_t bytes = (uint32_t)sizeof(MpTuple);
    uint16_t i;

    if (len > 1u) {
        bytes += ((uint32_t)len - 1u) * (uint32_t)sizeof(MpValue);
    }
    t = (MPX MpTuple *)new_obj(MP_TUPLE, bytes);
    if (t == NULL) {
        return mp_none();
    }
    t->len = len;
    for (i = 0; i < len; i++) {
        t->items[i].type = MP_NONE;
    }
    v.type = MP_TUPLE;
    v.u.p = t;
    return v;
}

static MPX MpDictEnt *dict_find(MPX MpDict *d, MpValue key)
{
    uint16_t i;
    MPX MpDictEnt *es = (MPX MpDictEnt *)d->ents;
    for (i = 0; i < d->len; i++) {
        if (mp_equal(es[i].key, key)) {
            return &es[i];
        }
    }
    return NULL;
}

static MPX MpDictEnt *dict_grow(MPX MpDict *d)
{
    uint16_t nc = (uint16_t)(d->cap ? (uint16_t)(d->cap * 2u) : 4u);
    MPX MpDictEnt *old = (MPX MpDictEnt *)d->ents;
    MPX MpDictEnt *es;
    uint16_t i;

    if (nc <= d->cap) {
        mp_error_set("dict too large");
        return NULL;
    }
    es = (MPX MpDictEnt *)mp_alloc((uint32_t)nc * (uint32_t)sizeof(MpDictEnt));
    if (es == NULL) {
        mp_error_set(msg_out_of_memory);
        return NULL;
    }
    for (i = 0; i < d->len; i++) {
        es[i] = old[i];
    }
    if (old != NULL) {
        mp_free(d->ents);
    }
    d->ents = es;
    d->cap = nc;
    return es;
}

MpValue mp_dict_new(void)
{
    MPX MpDict *d = (MPX MpDict *)new_obj(MP_DICT, (uint32_t)sizeof(MpDict));
    MpValue v;
    if (d == NULL) {
        return mp_none();
    }
    d->len = 0;
    d->cap = 0;
    d->ents = NULL;
    v.type = MP_DICT;
    v.u.p = d;
    return v;
}

int mp_dict_set(MpValue dict, MpValue key, MpValue val)
{
    MPX MpDict *d;
    MPX MpDictEnt *e;
    void *p = dict.u.p;

    if (dict.type != MP_DICT || p == NULL) {
        mp_error_set("expected dict");
        return -1;
    }
    d = (MPX MpDict *)p;
    e = dict_find(d, key);
    if (e == NULL) {
        if (d->len == d->cap) {
            e = dict_grow(d);
            if (e == NULL) {
                return -1;
            }
        }
        e = &((MPX MpDictEnt *)d->ents)[d->len];
        e->key = mp_retain(key);
        set_none(&e->val);
        d->len++;
    } else {
        if (e->val.type >= MP_STR) {
            release_p((MPX MpObj *)e->val.u.p);
        }
    }
    e->val = mp_retain(val);
    return 0;
}

int mp_dict_get(MpValue dict, MpValue key, MpValue *out)
{
    MPX MpDict *d;
    MPX MpDictEnt *e;
    void *p = dict.u.p;

    if (out != NULL) {
        set_none(out);
    }
    if (dict.type != MP_DICT || p == NULL) {
        return 0;
    }
    d = (MPX MpDict *)p;
    e = dict_find(d, key);
    if (e == NULL) {
        return 0;
    }
    if (out != NULL) {
        *out = mp_retain(e->val);
    }
    return 1;
}

int mp_dict_del(MpValue dict, MpValue key)
{
    MPX MpDict *d;
    MPX MpDictEnt *es;
    MPX MpDictEnt *e;
    uint16_t i;
    void *p = dict.u.p;

    if (dict.type != MP_DICT || p == NULL) {
        return 0;
    }
    d = (MPX MpDict *)p;
    e = dict_find(d, key);
    if (e == NULL) {
        return 0;
    }
    es = (MPX MpDictEnt *)d->ents;
    i = (uint16_t)(e - es);
    if (e->key.type >= MP_STR) {
        release_p((MPX MpObj *)e->key.u.p);
    }
    if (e->val.type >= MP_STR) {
        release_p((MPX MpObj *)e->val.u.p);
    }
    d->len--;
    for (; i < d->len; i++) {
        es[i] = es[i + 1u];
    }
    return 1;
}

/* ------------------------------------------------------------------------- */
/* Range / function / native / method / instance / module                    */
/* ------------------------------------------------------------------------- */
MpValue mp_range_new(mp_int_t start, mp_int_t stop, mp_int_t step)
{
    MPX MpRange *r = (MPX MpRange *)new_obj(MP_RANGE, (uint32_t)sizeof(MpRange));
    MpValue v;
    if (r == NULL) {
        return mp_none();
    }
    r->start = start;
    r->stop = stop;
    r->step = step;
    v.type = MP_RANGE;
    v.u.p = r;
    return v;
}

MpValue mp_func_new(struct MpNode *def)
{
    MPX MpFunc *f = (MPX MpFunc *)new_obj(MP_FUNC, (uint32_t)sizeof(MpFunc));
    MpValue v;
    if (f == NULL) {
        return mp_none();
    }
    mp_arena_pin();
    f->def = def;
    v.type = MP_FUNC;
    v.u.p = f;
    return v;
}

MpValue mp_method_new(MpNativeFn fn, MpValue self)
{
    MPX MpMethod *m = (MPX MpMethod *)new_obj(MP_METHOD, (uint32_t)sizeof(MpMethod));
    MpValue v;
    if (m == NULL) {
        return mp_none();
    }
    m->fn = fn;
    if (self.type >= MP_STR) {
        retain_p((MPX MpObj *)self.u.p);
    }
    m->self = self;
    v.type = MP_METHOD;
    v.u.p = m;
    return v;
}

MpValue mp_instance_new(uint8_t cls)
{
    MPX MpInstance *inst = (MPX MpInstance *)new_obj(
        MP_INSTANCE, (uint32_t)sizeof(MpInstance));
    MpValue v;
    uint8_t n = (uint8_t)(sizeof(MpInstance) - sizeof(MpObj));
    MPX uint8_t *q;
    if (inst == NULL) {
        return mp_none();
    }
    q = (MPX uint8_t *)&inst->cls;
    while (n-- > 0u) {
        *q++ = 0;
    }
    inst->cls = cls;
    v.type = MP_INSTANCE;
    v.u.p = inst;
    return v;
}

/* ------------------------------------------------------------------------- */
/* Truthiness / equality / ordering                                          */
/* ------------------------------------------------------------------------- */
static mp_int_t range_len(MPX MpRange *r);

int mp_truthy(MpValue v)
{
    uint8_t t = v.type;
    if (t == MP_NONE) {
        return 0;
    }
    if (t == MP_BOOL || t == MP_INT) {
        return v.u.i != 0;
    }
    if (t == MP_FLOAT) {
        return v.u.f != 0.0f;
    }
    if (t >= MP_STR && t <= MP_TUPLE) {
        return v.u.p != NULL && ((MPX MpStr *)v.u.p)->len != 0u;
    }
    if (t == MP_BYTES) {
        return v.u.p != NULL && ((MPX MpStr *)v.u.p)->len != 0u;
    }
    if (t == MP_DICT) {
        return v.u.p != NULL && ((MPX MpDict *)v.u.p)->len != 0u;
    }
    if (t == MP_RANGE) {
        return range_len((MPX MpRange *)v.u.p) > 0;
    }
    return 1;
}

static MPX MpValue eq_a;
static MPX MpValue eq_b;

static int value_equal(const MPX MpValue *a, const MPX MpValue *b,
                       uint8_t depth) MP_REENTRANT
{
    uint8_t ta = a->type;
    uint8_t tb = b->type;
    void *pa = a->u.p;
    void *pb = b->u.p;
    if (depth > 8u) {
        return 0;
    }
    if (ta >= MP_BOOL && ta <= MP_FLOAT &&
        tb >= MP_BOOL && tb <= MP_FLOAT) {
        if (ta == MP_FLOAT || tb == MP_FLOAT) {
            return num_f(a) == num_f(b);
        }
        return num_i(a) == num_i(b);
    }
    if (ta != tb) {
        return 0;
    }
    switch (ta) {
    case MP_NONE:
        return 1;
    case MP_STR:
    case MP_BYTES: {
        MPX MpStr *sa = (MPX MpStr *)pa;
        MPX MpStr *sb = (MPX MpStr *)pb;
        if (sa == NULL || sb == NULL) {
            return sa == sb;
        }
        return str_cmp(sa, sb) == 0;
    }
    case MP_LIST:
    case MP_TUPLE: {
        MPX MpValue *ia;
        MPX MpValue *ib;
        uint16_t i;
        uint16_t n;
        if (pa == NULL || pb == NULL) {
            return pa == pb;
        }
        n = ((MPX MpList *)pa)->len;
        if (n != ((MPX MpList *)pb)->len) {
            return 0;
        }
        ia = ta == MP_LIST
             ? (MPX MpValue *)((MPX MpList *)pa)->items
             : ((MPX MpTuple *)pa)->items;
        ib = ta == MP_LIST
             ? (MPX MpValue *)((MPX MpList *)pb)->items
             : ((MPX MpTuple *)pb)->items;
        for (i = 0; i < n; i++) {
            if (!value_equal(&ia[i], &ib[i], (uint8_t)(depth + 1u))) {
                return 0;
            }
        }
        return 1;
    }
    case MP_DICT: {
        MPX MpDict *da = (MPX MpDict *)pa;
        MPX MpDict *db = (MPX MpDict *)pb;
        MPX MpDictEnt *ea;
        MPX MpDictEnt *eb;
        uint16_t i, j;
        if (da == NULL || db == NULL) {
            return pa == pb;
        }
        if (da->len != db->len) {
            return 0;
        }
        ea = (MPX MpDictEnt *)da->ents;
        eb = (MPX MpDictEnt *)db->ents;
        for (i = 0; i < da->len; i++) {
            int found = 0;
            for (j = 0; j < db->len; j++) {
                if (value_equal(&ea[i].key, &eb[j].key, (uint8_t)(depth + 1u))) {
                    if (!value_equal(&ea[i].val, &eb[j].val, (uint8_t)(depth + 1u))) {
                        return 0;
                    }
                    found = 1;
                    break;
                }
            }
            if (!found) {
                return 0;
            }
        }
        return 1;
    }
    default:
        return pa == pb;
    }
}

int mp_equal(MpValue a, MpValue b)
{
    eq_a = a;
    eq_b = b;
    return value_equal(&eq_a, &eq_b, 0u);
}

int mp_compare(MpValue a, MpValue b, uint8_t op, int *out)
{
    uint8_t ta = a.type;
    uint8_t tb = b.type;
    int cmp;

    if (out == NULL) {
        mp_error_set(msg_invalid_comparison_target);
        return 0;
    }
    if (op == OP_EQ || op == OP_NE) {
        int eq = mp_equal(a, b);
        *out = op == OP_EQ ? eq : !eq;
        return 1;
    }
    if (ta >= MP_BOOL && ta <= MP_FLOAT &&
        tb >= MP_BOOL && tb <= MP_FLOAT) {
        if (ta == MP_FLOAT || tb == MP_FLOAT) {
            float fa = ta == MP_FLOAT ? a.u.f : (float)a.u.i;
            float fb = tb == MP_FLOAT ? b.u.f : (float)b.u.i;
            cmp = fa < fb ? -1 : (fa > fb ? 1 : 0);
        } else {
            mp_int_t ia = a.u.i;
            mp_int_t ib = b.u.i;
            cmp = ia < ib ? -1 : (ia > ib ? 1 : 0);
        }
    } else if (ta == tb && (ta == MP_STR || ta == MP_BYTES)) {
        MPX MpStr *sa = (MPX MpStr *)a.u.p;
        MPX MpStr *sb = (MPX MpStr *)b.u.p;
        if (sa == NULL || sb == NULL) {
            mp_error_set(msg_unorderable_types);
            return 0;
        }
        cmp = str_cmp(sa, sb);
    } else {
        mp_error_set(msg_unorderable_types);
        return 0;
    }
    *out = op == OP_LT ? (cmp < 0) :
           (op == OP_LE ? (cmp <= 0) :
            (op == OP_GT ? (cmp > 0) : (cmp >= 0)));
    return 1;
}

/* ------------------------------------------------------------------------- */
/* Sequence protocol                                                         */
/* ------------------------------------------------------------------------- */
static mp_int_t range_len(MPX MpRange *r)
{
    mp_int_t start;
    mp_int_t stop;
    mp_int_t step;
    uint32_t span;
    uint32_t st;

    if (r == NULL) {
        return 0;
    }
    start = r->start;
    stop = r->stop;
    step = r->step;
    if (step == 0) {
        return 0;
    }
    if (step > 0) {
        if (start >= stop) {
            return 0;
        }
        span = (uint32_t)stop - (uint32_t)start;
        st = (uint32_t)step;
    } else {
        if (start <= stop) {
            return 0;
        }
        span = (uint32_t)start - (uint32_t)stop;
        st = 0u - (uint32_t)step;
    }
    return (mp_int_t)((span - 1u) / st + 1u);
}

mp_int_t mp_seq_len(MpValue v)
{
    uint8_t t = v.type;
    if (t >= MP_STR && t <= MP_TUPLE) {
        return v.u.p != NULL ? (mp_int_t)((MPX MpStr *)v.u.p)->len : 0;
    }
    if (t == MP_BYTES) {
        return v.u.p != NULL ? (mp_int_t)((MPX MpStr *)v.u.p)->len : 0;
    }
    if (t == MP_DICT) {
        return v.u.p != NULL ? (mp_int_t)((MPX MpDict *)v.u.p)->len : 0;
    }
    if (t == MP_RANGE) {
        return range_len((MPX MpRange *)v.u.p);
    }
    return -1;
}

int mp_seq_get(MpValue v, mp_int_t idx, MpValue *out)
{
    uint8_t t = v.type;
    void *p = v.u.p;
    mp_int_t len;
    MpValue res;

    if (out == NULL) {
        return 0;
    }
    set_none(out);
    if (p == NULL) {
        return 0;
    }
    if (t >= MP_STR && t <= MP_TUPLE) {
        len = (mp_int_t)((MPX MpStr *)p)->len;
    } else if (t == MP_BYTES) {
        len = (mp_int_t)((MPX MpStr *)p)->len;
    } else if (t == MP_DICT) {
        len = (mp_int_t)((MPX MpDict *)p)->len;
    } else if (t == MP_RANGE) {
        len = range_len((MPX MpRange *)p);
    } else {
        return 0;
    }
    if (idx < 0) {
        idx += len;
    }
    if (idx < 0 || idx >= len) {
        return 0;
    }
    if (t == MP_STR) {
        MPX MpStr *s = (MPX MpStr *)p;
        res = mp_str_new(&s->buf[idx], 1u);
        if (res.type != MP_STR) {
            return 0;
        }
    } else if (t == MP_BYTES) {
        MPX MpStr *s = (MPX MpStr *)p;
        res.type = MP_INT;
        res.u.i = (mp_int_t)(uint8_t)s->buf[idx];
    } else if (t == MP_RANGE) {
        MPX MpRange *r = (MPX MpRange *)p;
        res.type = MP_INT;
        res.u.i = (mp_int_t)((uint32_t)r->start +
                             (uint32_t)idx * (uint32_t)r->step);
    } else if (t == MP_DICT) {
        MPX MpDictEnt *es = (MPX MpDictEnt *)((MPX MpDict *)p)->ents;
        res = es[idx].key;
        if (res.type >= MP_STR) {
            retain_p((MPX MpObj *)res.u.p);
        }
    } else {
        MPX MpValue *items;
        if (t == MP_LIST) {
            items = (MPX MpValue *)((MPX MpList *)p)->items;
        } else {
            items = ((MPX MpTuple *)p)->items;
        }
        res = items[idx];
        if (res.type >= MP_STR) {
            retain_p((MPX MpObj *)res.u.p);
        }
    }
    *out = res;
    return 1;
}

/* ------------------------------------------------------------------------- */
/* Conversions                                                               */
/* ------------------------------------------------------------------------- */
int mp_to_int(MpValue v, mp_int_t *out)
{
    uint8_t t = v.type;
    mp_int_t res;

    if (out == NULL) {
        mp_error_set(msg_invalid_int_target);
        return 0;
    }
    if (t == MP_INT || t == MP_BOOL) {
        res = v.u.i;
    } else if (t == MP_FLOAT) {
        res = (mp_int_t)v.u.f;
    } else if (t == MP_STR) {
        MPX MpStr *s = (MPX MpStr *)v.u.p;
        const char *p;
        uint8_t neg = 0u;
        uint8_t any = 0u;
        uint32_t acc = 0u;
        int d;

        if (s == NULL) {
            goto bad_int;
        }
        p = s->buf;
        while (ws_val(*p)) {
            p++;
        }
        if (*p == '+' || *p == '-') {
            neg = *p == '-';
            p++;
        }
        while ((d = dec_val(*p)) >= 0) {
            any = 1u;
            acc = acc * 10u + (uint32_t)d;
            p++;
        }
        while (ws_val(*p)) {
            p++;
        }
        if (!any || *p != '\0') {
            goto bad_int;
        }
        res = neg ? (mp_int_t)(0u - acc) : (mp_int_t)acc;
    } else {
        mp_error_set(msg_cannot_convert_to_int);
        return 0;
    }
    *out = res;
    return 1;
bad_int:
    mp_error_set(msg_invalid_int);
    return 0;
}

/* Both source literals and float(text) start here at the exponent marker. */
const char *mp_parse_exponent(const char **cursor, float *value)
{
    const char *p = *cursor + 1;
    uint8_t neg = *p == '-';
    int n = 0;
    if (neg || *p == '+') p++;
    if (*p < '0' || *p > '9') return msg_invalid_number;
    do {
        n = n * 10 + (*p++ - '0');
        if (n > 200) return msg_number_out_of_range;
    } while (*p >= '0' && *p <= '9');
    while (n-- > 0) *value *= neg ? 0.1f : 10.0f;
    *cursor = p;
    return NULL;
}

int mp_to_float(MpValue v, float *out)
{
    uint8_t t = v.type;
    float res;

    if (out == NULL) {
        mp_error_set(msg_invalid_float_target);
        return 0;
    }
    if (t == MP_FLOAT) {
        res = v.u.f;
    } else if (t == MP_INT || t == MP_BOOL) {
        res = (float)v.u.i;
    } else if (t == MP_STR) {
        MPX MpStr *s = (MPX MpStr *)v.u.p;
        const char *p;
        uint8_t neg = 0u;
        uint8_t any = 0u;
        uint8_t dot = 0u;
        float val = 0.0f;
        float frac = 0.1f;
        int d;

        if (s == NULL) {
            goto bad_float;
        }
        p = s->buf;
        while (ws_val(*p)) {
            p++;
        }
        if (*p == '+' || *p == '-') {
            neg = *p == '-';
            p++;
        }
        for (;;) {
            d = dec_val(*p);
            if (d >= 0) {
                if (dot == 0u) {
                    val = val * 10.0f + (float)d;
                } else {
                    val += (float)d * frac;
                    frac *= 0.1f;
                }
                any = 1u;
                p++;
            } else if (*p == '.' && dot == 0u) {
                dot = 1u;
                p++;
            } else {
                break;
            }
        }
        if ((*p == 'e' || *p == 'E') && mp_parse_exponent(&p, &val)) {
            goto bad_float;
        }
        while (ws_val(*p)) {
            p++;
        }
        if (!any || p != s->buf + s->len) {
            goto bad_float;
        }
        if (neg) {
            val = -val;
        }
        res = val;
    } else {
        mp_error_set(msg_cannot_convert_to_float);
        return 0;
    }
    *out = res;
    return 1;
bad_float:
    mp_error_set(msg_invalid_float);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Type names                                                                */
/* ------------------------------------------------------------------------- */
static const char *const type_names[] = {
    "NoneType", "bool", "int", "float", "str", "list", "tuple", "dict",
    "function", "builtin_function", "module", "range", "object", "method",
    "bytes", "file", "OSError"
};

static const char *const cls_names[] = {
    "object", "Pin", "ADC", "PWM", "UART", "SPI", "I2C", "Timer"
};

const char *mp_type_name(uint8_t type)
{
    if (type < (uint8_t)(sizeof(type_names) / sizeof(type_names[0]))) {
        return type_names[type];
    }
    return "object";
}

const char *mp_type_name_value(MpValue v)
{
    if (v.type == MP_INSTANCE && v.u.p != NULL) {
        uint8_t cls = ((MPX MpInstance *)v.u.p)->cls;
        if (cls <= MP_CLS_TIMER) {
            return cls_names[cls];
        }
        return "object";
    }
    return mp_type_name(v.type);
}

/* ------------------------------------------------------------------------- */
/* Formatting                                                                */
/* ------------------------------------------------------------------------- */
uint16_t mp_fmt_int(char *buf, uint16_t size, mp_int_t v, uint8_t base,
                    uint8_t prefix)
{
    char tmp[12];
    uint8_t n = 0u, neg = 0u;
    uint32_t u;
    uint16_t i = 0u;
    (void)base;
    (void)prefix;
    if (buf == NULL || size == 0u) return 0;
    if (v < 0) { neg = 1u; u = 0u - (uint32_t)v; } else { u = (uint32_t)v; }
    do {
        tmp[n++] = (char)('0' + (u % 10u));
        u /= 10u;
    } while (u != 0u);
    if (neg && i + 1u < size) buf[i++] = '-';
    while (n > 0u && i + 1u < size) buf[i++] = tmp[--n];
    buf[i] = '\0';
    return i;
}

uint16_t mp_fmt_float(char *buf, uint16_t size, float v)
{
    uint16_t pos = 0u;
    uint8_t cls;
    int exp10 = 0;
    mp_int_t ip, frac;
    char digits[7];
    const char *s;
    uint16_t n;

    if (buf == NULL || size == 0u) return 0;
    cls = mp_float_class(v);
    if (cls != 0u) {
        s = cls == 3u ? "nan" : (cls == 2u ? "-inf" : "inf");
    } else {
        if (v < 0.0f) {
            if (pos + 1u < size) buf[pos++] = '-';
            v = -v;
        }
        /* Keep the integer conversion within the signed 32-bit range. */
        if (v >= 2147483648.0f || (v > 0.0f && v < 0.00001f)) {
            while (v >= 10.0f) { v /= 10.0f; exp10++; }
            while (v > 0.0f && v < 1.0f) { v *= 10.0f; exp10--; }
        }
        ip = (mp_int_t)v;
        frac = (mp_int_t)((v - (float)ip) * 100000.0f + 0.5f);
        if (frac >= 100000L) {
            frac = 0;
            ip++;
        }
        if (exp10 && ip == 10) { ip = 1; exp10++; }
        pos += mp_fmt_int(buf + pos, (uint16_t)(size - pos), ip, 10u, 0u);
        /* The leading 1 preserves all five fractional places, including zeros. */
        n = mp_fmt_int(digits, sizeof(digits), 100000L + frac, 10u, 0u);
        digits[0] = '.';
        while (n > 2u && digits[n - 1u] == '0') digits[--n] = '\0';
        s = digits;
    }
    while (*s && pos + 1u < size) buf[pos++] = *s++;
    if (exp10) {
        if (pos + 1u < size) buf[pos++] = 'e';
        if (exp10 > 0 && pos + 1u < size) buf[pos++] = '+';
        pos += mp_fmt_int(buf + pos, (uint16_t)(size - pos), exp10, 10u, 0u);
    }
    buf[pos] = '\0';
    return pos;
}

/* ------------------------------------------------------------------------- */
/* str / repr                                                                */
/* ------------------------------------------------------------------------- */
#define FMT_LIMIT 512u

static MPX char *fmt_buf;
static uint16_t fmt_len;
static uint16_t fmt_cap;
static MPX MpValue fmt_top;

static void rc(char ch)
{
    if (fmt_len < fmt_cap) {
        fmt_buf[fmt_len++] = ch;
    }
}

static void rs(const char *s)
{
    if (s == NULL) {
        return;
    }
    while (*s != '\0' && fmt_len < fmt_cap) {
        fmt_buf[fmt_len++] = *s++;
    }
}

/* to_str_common reserves one extra byte for the terminator. Write directly
 * to that buffer so recursive formatting never passes a stack array to C251. */
static void ri(mp_int_t v)
{
    fmt_len += mp_fmt_int(fmt_buf + fmt_len, (uint16_t)(fmt_cap - fmt_len + 1u),
                          v, 10u, 0u);
}

/* Length of a valid UTF-8 sequence at p, or 0 if invalid/truncated. */
static uint8_t utf8_seq_len(const MPX char *p, uint16_t rem)
{
    uint8_t c = (uint8_t)p[0];
    uint8_t c1;

    if (c < 0xC2u) {
        return 0u;
    }
    if (c <= 0xDFu) {
        if (rem < 2u) return 0u;
        c1 = (uint8_t)p[1];
        return (c1 & 0xC0u) == 0x80u ? 2u : 0u;
    }
    if (c >= 0xE0u && c <= 0xEFu) {
        uint8_t c2;
        if (rem < 3u) return 0u;
        c1 = (uint8_t)p[1];
        c2 = (uint8_t)p[2];
        if ((c2 & 0xC0u) != 0x80u) return 0u;
        if (c == 0xE0u) return (c1 >= 0xA0u && c1 <= 0xBFu) ? 3u : 0u;
        if (c == 0xEDu) return (c1 >= 0x80u && c1 <= 0x9Fu) ? 3u : 0u;
        return (c1 & 0xC0u) == 0x80u ? 3u : 0u;
    }
    if (c >= 0xF0u && c <= 0xF4u) {
        uint8_t c2, c3;
        if (rem < 4u) return 0u;
        c1 = (uint8_t)p[1];
        c2 = (uint8_t)p[2];
        c3 = (uint8_t)p[3];
        if ((c2 & 0xC0u) != 0x80u || (c3 & 0xC0u) != 0x80u) return 0u;
        if (c == 0xF0u) return (c1 >= 0x90u && c1 <= 0xBFu) ? 4u : 0u;
        if (c == 0xF4u) return (c1 >= 0x80u && c1 <= 0x8Fu) ? 4u : 0u;
        return (c1 & 0xC0u) == 0x80u ? 4u : 0u;
    }
    return 0u;
}

static void str_repr(MPX MpStr *s)
{
    const char *hex = "0123456789abcdef";
    uint16_t len = s->len;
    uint16_t i;

    rc('\'');
    for (i = 0; i < len; i++) {
        uint8_t ch = (uint8_t)s->buf[i];
        if (ch == '\\' || ch == '\'') {
            rc('\\');
            rc((char)ch);
        } else if (ch == '\n' || ch == '\r' || ch == '\t') {
            rc('\\');
            rc(ch == '\n' ? 'n' : (ch == '\r' ? 'r' : 't'));
        } else if (ch < 32u || ch == 127u) {
            rc('\\');
            rc('x');
            rc(hex[(ch >> 4) & 0x0Fu]);
            rc(hex[ch & 0x0Fu]);
        } else if (ch >= 128u) {
            uint8_t n = utf8_seq_len(&s->buf[i], (uint16_t)(len - i));
            if (n != 0u) {
                uint8_t j;
                for (j = 0; j < n; j++) {
                    rc(s->buf[i + j]);
                }
                i = (uint16_t)(i + n - 1u);
            } else {
                rc('\\');
                rc('x');
                rc(hex[(ch >> 4) & 0x0Fu]);
                rc(hex[ch & 0x0Fu]);
            }
        } else {
            rc((char)ch);
        }
    }
    rc('\'');
}

static uint8_t bytes_escape_len(uint8_t ch)
{
    if (ch == '\\' || ch == '\'' || ch == '\n' || ch == '\r' || ch == '\t') {
        return 2u;
    }
    if (ch < 32u || ch >= 127u) {
        return 4u;
    }
    return 1u;
}

/* Nested bytes follow the normal 512-byte formatting buffer. */
static void bytes_repr(MPX MpStr *s)
{
    const char *hex = "0123456789abcdef";
    uint16_t len = s->len;
    uint16_t i;

    rc('b');
    rc('\'');
    for (i = 0; i < len; i++) {
        uint8_t ch = (uint8_t)s->buf[i];
        if (ch == '\\' || ch == '\'') {
            rc('\\');
            rc((char)ch);
        } else if (ch == '\n' || ch == '\r' || ch == '\t') {
            rc('\\');
            rc(ch == '\n' ? 'n' : (ch == '\r' ? 'r' : 't'));
        } else if (ch < 32u || ch >= 127u) {
            rc('\\');
            rc('x');
            rc(hex[(ch >> 4) & 0x0Fu]);
            rc(hex[ch & 0x0Fu]);
        } else {
            rc((char)ch);
        }
    }
    rc('\'');
}

/* Top-level bytes repr/str is not subject to the 512-byte limit so tools
 * such as mpremote can print(binary chunks) losslessly. */
static MpValue bytes_to_str(MpValue v)
{
    MPX MpStr *s = (MPX MpStr *)v.u.p;
    const char *hex = "0123456789abcdef";
    MpValue res;
    MPX MpStr *o;
    uint32_t total = 3u;
    uint16_t i, k = 0;

    if (s == NULL) {
        return mp_str_new("b''", 3u);
    }
    for (i = 0; i < s->len; i++) {
        total += (uint32_t)bytes_escape_len((uint8_t)s->buf[i]);
    }
    if (total > 65534u) {
        mp_error_set("string too long");
        return mp_none();
    }
    res = mp_str_alloc((uint16_t)total);
    if (res.type != MP_STR) {
        return mp_none();
    }
    o = (MPX MpStr *)res.u.p;
    o->buf[k++] = 'b';
    o->buf[k++] = '\'';
    for (i = 0; i < s->len; i++) {
        uint8_t ch = (uint8_t)s->buf[i];
        if (ch == '\\' || ch == '\'') {
            o->buf[k++] = '\\';
            o->buf[k++] = (char)ch;
        } else if (ch == '\n' || ch == '\r' || ch == '\t') {
            o->buf[k++] = '\\';
            o->buf[k++] = ch == '\n' ? 'n' : (ch == '\r' ? 'r' : 't');
        } else if (ch < 32u || ch >= 127u) {
            o->buf[k++] = '\\';
            o->buf[k++] = 'x';
            o->buf[k++] = hex[(ch >> 4) & 0x0Fu];
            o->buf[k++] = hex[ch & 0x0Fu];
        } else {
            o->buf[k++] = (char)ch;
        }
    }
    o->buf[k] = '\'';
    return res;
}

static void fmt_repr(const MPX MpValue *v, uint8_t depth) MP_REENTRANT
{
    uint8_t t = v->type;
    if (depth > 3u) {
        rs("...");
        return;
    }
    switch (t) {
    case MP_NONE:
        rs("None");
        break;
    case MP_BOOL:
        rs(v->u.i ? "True" : "False");
        break;
    case MP_INT:
        ri(v->u.i);
        break;
    case MP_FLOAT:
        fmt_len += mp_fmt_float(fmt_buf + fmt_len,
                                (uint16_t)(fmt_cap - fmt_len + 1u), v->u.f);
        break;
    case MP_STR: {
        void *pv = v->u.p;
        if (pv != NULL) {
            str_repr((MPX MpStr *)pv);
        } else {
            rs("''");
        }
        break;
    }
    case MP_BYTES: {
        void *pv = v->u.p;
        if (pv != NULL) {
            bytes_repr((MPX MpStr *)pv);
        } else {
            rs("b''");
        }
        break;
    }
    case MP_OSERROR: {
        void *pv = v->u.p;
        if (pv != NULL && ((MPX MpStr *)pv)->len) {
            rs("OSError(");
            str_repr((MPX MpStr *)pv);
            rc(')');
        } else {
            rs("OSError()");
        }
        break;
    }
    case MP_FILE:
        rs("<file>");
        break;
    case MP_LIST:
    case MP_TUPLE: {
        MPX MpValue *items;
        void *pv = v->u.p;
        uint16_t i;
        uint16_t len = 0;
        uint8_t is_t = t == MP_TUPLE;
        if (pv != NULL) {
            len = ((MPX MpList *)pv)->len;
            items = is_t ? ((MPX MpTuple *)pv)->items
                         : (MPX MpValue *)((MPX MpList *)pv)->items;
        } else {
            items = NULL;
        }
        rc(is_t ? '(' : '[');
        for (i = 0; i < len; i++) {
            if (i != 0u) {
                rs(", ");
            }
            fmt_repr(&items[i], (uint8_t)(depth + 1u));
        }
        if (is_t && len == 1u) {
            rc(',');
        }
        rc(is_t ? ')' : ']');
        break;
    }
    case MP_DICT: {
        MPX MpDict *d = (MPX MpDict *)v->u.p;
        MPX MpDictEnt *es = NULL;
        uint16_t i;
        if (d != NULL) {
            es = (MPX MpDictEnt *)d->ents;
        }
        rc('{');
        if (d != NULL) {
            for (i = 0; i < d->len; i++) {
                if (i != 0u) {
                    rs(", ");
                }
                fmt_repr(&es[i].key, (uint8_t)(depth + 1u));
                rs(": ");
                fmt_repr(&es[i].val, (uint8_t)(depth + 1u));
            }
        }
        rc('}');
        break;
    }
    case MP_RANGE: {
        MPX MpRange *r = (MPX MpRange *)v->u.p;
        rs("range(");
        if (r != NULL) {
            ri(r->start);
            rs(", ");
            ri(r->stop);
            if (r->step != 1) {
                rs(", ");
                ri(r->step);
            }
        }
        rc(')');
        break;
    }
    case MP_FUNC: {
        MPX MpFunc *f = (MPX MpFunc *)v->u.p;
        rs("<function ");
        if (f != NULL && f->def != NULL && f->def->name != NULL) {
            rs(f->def->name);
        } else {
            rs("?");
        }
        rc('>');
        break;
    }
    case MP_NATIVE:
        rs("<built-in>");
        break;
    case MP_MODULE: {
        MpModule *m = (MpModule *)v->u.p;
        rs("<module '");
        if (m != NULL && m->name != NULL) {
            rs(m->name);
        }
        rs("'>");
        break;
    }
    case MP_INSTANCE: {
        uint8_t cls = ((MPX MpInstance *)v->u.p)->cls;
        rc('<');
        rs(cls <= MP_CLS_TIMER ? cls_names[cls] : "object");
        rc('>');
        break;
    }
    case MP_METHOD:
        rs("<bound method>");
        break;
    default:
        rs("<object>");
        break;
    }
}

static MpValue to_str_common(const MpValue *v, int as_str)
{
    uint8_t t = v->type;
    char *buf;
    MpValue res;

    if (t == MP_BYTES) {
        return bytes_to_str(*v);
    }
    if (as_str && (t == MP_STR || t == MP_OSERROR)) {
        MPX MpStr *s = (MPX MpStr *)v->u.p;
        const char *d = NULL;
        uint16_t len = 0;
        if (s != NULL) {
            d = s->buf;
            len = s->len;
        }
        return mp_str_new(d, len);
    }
    buf = (char *)mp_alloc(FMT_LIMIT + 1u);
    if (buf == NULL) {
        mp_error_set(msg_out_of_memory);
        return mp_none();
    }
    fmt_top = *v;
    fmt_buf = (MPX char *)buf;
    fmt_len = 0u;
    fmt_cap = FMT_LIMIT;
    fmt_repr(&fmt_top, 0u);
    buf[fmt_len] = '\0';
    res = mp_str_new(buf, fmt_len);
    mp_free(buf);
    return res;
}

MpValue mp_to_str(MpValue v)
{
    return to_str_common(&v, 1);
}

MpValue mp_to_repr(MpValue v)
{
    return to_str_common(&v, 0);
}

/* ------------------------------------------------------------------------- */
/* Global variable table                                                     */
/* ------------------------------------------------------------------------- */
typedef struct GlobalEnt {
    char   *name;
    MpValue val;
} GlobalEnt;

static GlobalEnt globals_table[MP_MAX_GLOBALS];
static uint16_t globals_count;

static MPX GlobalEnt *global_find(const char *name)
{
    MPX GlobalEnt *g = (MPX GlobalEnt *)globals_table;
    uint16_t i;

    for (i = 0; i < globals_count; i++, g++) {
        if (s_eq(g->name, name)) {
            return g;
        }
    }
    return NULL;
}

void mp_globals_init(void)
{
    globals_count = 0;
}

void mp_globals_clear(void)
{
    MPX GlobalEnt *g = (MPX GlobalEnt *)globals_table;
    uint16_t i;
    for (i = 0; i < globals_count; i++, g++) {
        mp_free(g->name);
        if (g->val.type >= MP_STR) {
            release_p((MPX MpObj *)g->val.u.p);
        }
    }
    globals_count = 0;
}

int mp_global_set(const char *name, MpValue v)
{
    MPX GlobalEnt *g;
    char *copy;

    if (name == NULL) {
        mp_error_set("invalid global name");
        return -1;
    }
    g = global_find(name);
    if (g == NULL) {
        if (globals_count >= MP_MAX_GLOBALS) {
            mp_error_set("too many globals");
            return -1;
        }
        copy = dup_cstr(name);
        if (copy == NULL) {
            mp_error_set(msg_out_of_memory);
            return -1;
        }
        g = (MPX GlobalEnt *)globals_table + globals_count;
        g->name = copy;
        g->val.type = MP_NONE;
        globals_count++;
    }
    if (v.type >= MP_STR) {
        retain_p((MPX MpObj *)v.u.p);
    }
    if (g->val.type >= MP_STR) {
        release_p((MPX MpObj *)g->val.u.p);
    }
    g->val = v;
    return 0;
}

int mp_global_del(const char *name)
{
    MPX GlobalEnt *base = (MPX GlobalEnt *)globals_table;
    MPX GlobalEnt *g;
    uint16_t idx;

    if (name == NULL) {
        return 0;
    }
    g = global_find(name);
    if (g == NULL) {
        return 0;
    }
    mp_free(g->name);
    if (g->val.type >= MP_STR) {
        release_p((MPX MpObj *)g->val.u.p);
    }
    idx = (uint16_t)(g - base);
    globals_count--;
    if (idx < globals_count) {
        base[idx] = base[globals_count];
    }
    return 1;
}

int mp_global_get(const char *name, MpValue *out)
{
    MPX GlobalEnt *g;

    if (out == NULL) {
        return 0;
    }
    set_none(out);
    if (name == NULL) {
        return 0;
    }
    g = global_find(name);
    if (g == NULL) {
        return 0;
    }
    if (g->val.type >= MP_STR) {
        retain_p((MPX MpObj *)g->val.u.p);
    }
    *out = g->val;
    return 1;
}
