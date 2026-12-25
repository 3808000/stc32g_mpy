/* File objects on the single volume selected by MP_FS_BACKEND. */
#include "mp_vfs.h"
#if MP_ENABLE_VFS
#include "mp_ast.h"

enum { F_READ = 1, F_WRITE = 2, F_BINARY = 4, F_APPEND = 8 };
typedef struct {
    MpObj h;
    uint8_t slot, flags;
    uint16_t pos, size;
    MpValue name;
    char mode[4];
} MpFile;

/* A single writer excludes other opens. Readers can share a stable slot.
 * Each write is committed before returning, so close needs no allocation. */
static uint8_t readers[16];
static uint16_t writers;

static int same(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

void mp_vfs_reset(void)
{
    uint8_t i;
    for (i = 0; i < 16u; i++) readers[i] = 0;
    writers = 0;
    mp_path_reset();
}

int mp_vfs_writing(uint8_t slot)
{
    return (writers & (1u << slot)) != 0u;
}

int mp_vfs_busy(uint8_t slot)
{
    return readers[slot] || mp_vfs_writing(slot);
}

static MpValue file_error(uint8_t type, const char *msg)
{
    mp_exc_set(type, 0u, msg);
    return mp_none();
}

static int parse_mode(MpStr *s, MpFile *f)
{
    uint8_t i, plus = 0, kind = 0;
    char mode = 0;
    if (s->len > 3u) return 0;
    for (i = 0; i < s->len; i++) {
        char ch = s->buf[i];
        f->mode[i] = ch;
        switch (ch) {
        case 'a': case 'r': case 'x': case 'w':
            if (mode) return 0;
            mode = ch;
            break;
        case 'b': case 't':
            if (kind) return 0;
            kind = (uint8_t)ch;
            break;
        case '+':
            if (plus) return 0;
            plus = 1;
            break;
        default: return 0;
        }
    }
    f->mode[i] = 0;
    f->flags = plus ? F_READ | F_WRITE : (mode == 'r' ? F_READ : F_WRITE);
    if (kind == 'b') f->flags |= F_BINARY;
    if (mode == 'a') f->flags |= F_APPEND;
    return mode;
}

MpValue mp_vfs_open(const MpCall *c)
{
    MpFile *f;
    MpValue v;
    const MpValue *arg[3];
    uint16_t i, k;
    int err, mode = 'r';
    if (c->nargs > 2u) goto bad_args;
    for (i = 0; i < 3u; i++) arg[i] = i < c->nargs ? c->args + i : NULL;
    for (i = 0; i < c->nkw; i++) {
        if (same(c->kwnames[i], "file")) k = 0;
        else if (same(c->kwnames[i], "mode")) k = 1;
        else if (same(c->kwnames[i], "encoding")) k = 2;
        else goto bad_args;
        if (arg[k]) goto bad_args;
        arg[k] = c->kwvals + i;
    }
    if (!arg[0] || arg[0]->type != MP_STR || (arg[1] && arg[1]->type != MP_STR))
        goto bad_args;
    f = (MpFile *)mp_alloc(sizeof(MpFile));
    if (!f) return file_error(MP_EXC_MEMORY_ERROR, msg_out_of_memory);
    f->mode[0] = 'r'; f->mode[1] = 0;
    f->flags = F_READ;
    if (arg[1]) mode = parse_mode((MpStr *)arg[1]->u.p, f);
    if (!mode) {
        mp_free(f);
        return file_error(MP_EXC_VALUE_ERROR, "invalid file mode");
    }
    if (arg[2] && arg[2]->type != MP_NONE) {
        MpStr *s = (MpStr *)arg[2]->u.p;
        if ((f->flags & F_BINARY) || arg[2]->type != MP_STR ||
            (!same(s->buf, "utf-8") && !same(s->buf, "UTF-8") && !same(s->buf, "utf8"))) {
            mp_free(f);
            return file_error(MP_EXC_VALUE_ERROR, "expected UTF-8 text mode");
        }
    }
#ifdef MP_FS_PROBE
    if (f->flags & F_WRITE) { mp_free(f); return mp_os_error(30); }
#endif
    err = mp_path_open(*arg[0], (char)mode, &f->slot, &f->size);
    if (!err && (f->flags & F_WRITE) && mp_vfs_busy(f->slot)) err = 16;
    if (!err && readers[f->slot] == 255u) err = 24;
    if (err) { mp_free(f); return mp_os_error(err); }
    if (f->flags & F_WRITE) writers |= (uint16_t)(1u << f->slot);
    else readers[f->slot]++;
    f->h.type = MP_FILE;
    f->h.ref = 1;
    f->pos = mode == 'a' ? f->size : 0;
    f->name = mp_retain(*arg[0]);
    v.type = MP_FILE;
    v.u.p = f;
    return v;
bad_args:
    return file_error(MP_EXC_TYPE_ERROR, "expected open(file, mode='r')");
}

static void close_file(MpFile *f)
{
    if (!f->flags) return;
    if (f->flags & F_WRITE) writers &= (uint16_t)~(1u << f->slot);
    else readers[f->slot]--;
    f->flags = 0;
}

void mp_file_release(void *obj)
{
    MpFile *f = (MpFile *)obj;
    close_file(f);
    mp_release(f->name);
}

int mp_file_enter(MpValue file)
{
    if (((MpFile *)file.u.p)->flags) return 0;
    mp_exc_set(MP_EXC_VALUE_ERROR, 0u, "I/O operation on closed file");
    return -1;
}

void mp_file_close(MpValue file)
{
    close_file((MpFile *)file.u.p);
}

int mp_file_attr(MpValue file, const char *name, MpValue *out)
{
    MpFile *f = (MpFile *)file.u.p;
    if (same(name, "closed")) *out = mp_bool(!f->flags);
    else if (same(name, "mode")) *out = mp_str_cstr(f->mode);
    else if (same(name, "name")) *out = mp_retain(f->name);
    else return 0;
    return 1;
}

static int check_file(MpFile *f, uint8_t need)
{
    if (!f->flags) {
        mp_exc_set(MP_EXC_VALUE_ERROR, 0u, "I/O operation on closed file");
        return 0;
    }
    if (need && !(f->flags & need)) {
        mp_os_error(9);
        return 0;
    }
    return 1;
}

static MpFile *method_file(const MpCall *c, uint8_t min, uint8_t max, uint8_t need)
{
    MpFile *f = (MpFile *)c->self.u.p;
    if (c->nargs < min || c->nargs > max || c->nkw) {
        mp_exc_set(MP_EXC_TYPE_ERROR, 0, "invalid file arguments");
        return NULL;
    }
    return check_file(f, need) ? f : NULL;
}

/* Resolve a character or line limit in bounded chunks before allocating.
 * File offsets remain byte offsets even for UTF-8 text streams. */
static int read_length(MpFile *f, uint16_t *len, mp_int_t limit, uint8_t line)
{
    uint8_t buf[64];
    uint16_t off = 0, n, i;
    int err;
    while (off < *len) {
        n = *len - off;
        if (n > sizeof(buf)) n = sizeof(buf);
        err = mp_store_read(f->slot, f->pos + off, buf, n);
        if (err) return err;
        for (i = 0; i < n; i++) {
            if (limit >= 0 && (buf[i] & 0xc0u) != 0x80u) {
                if (!limit) { *len = off + i; return 0; }
                limit--;
            }
            if (line && buf[i] == '\n') { *len = off + i + 1u; return 0; }
        }
        off += n;
    }
    return 0;
}

static MpValue read_part(MpFile *f, mp_int_t limit, uint8_t line)
{
    uint16_t n = f->pos < f->size ? f->size - f->pos : 0;
    MpValue v;
    MpStr *s;
    int err;
    if (limit == 0) n = 0;
    if (f->flags & F_BINARY) {
        if (limit >= 0 && limit < (mp_int_t)n) n = (uint16_t)limit;
        limit = -1;
    }
    if (n) {
        err = mp_store_ready();
        if (!err && (line || (limit > 0 && limit < (mp_int_t)n)))
            err = read_length(f, &n, limit, line);
        if (err) return mp_os_error(err);
    }
    v = mp_str_alloc(n);
    if (v.type != MP_STR) return mp_none();
    s = (MpStr *)v.u.p;
    if (n) {
        err = mp_store_read(f->slot, f->pos, (uint8_t *)s->buf, n);
        if (err) { mp_release(v); return mp_os_error(err); }
        if (!(f->flags & F_BINARY) && !mp_utf8_valid((const uint8_t *)s->buf, n)) {
            mp_release(v);
            return file_error(MP_EXC_VALUE_ERROR, "invalid UTF-8");
        }
        f->pos += n;
    }
    if (f->flags & F_BINARY) v.type = s->h.type = MP_BYTES;
    return v;
}

static MpValue read_method(const MpCall *c, uint8_t line)
{
    MpFile *f = method_file(c, 0, 1, F_READ);
    mp_int_t n = -1;
    if (!f) return mp_none();
    if (c->nargs && c->args[0].type != MP_NONE) {
        if (c->args[0].type != MP_INT) return file_error(MP_EXC_TYPE_ERROR, "expected int");
        n = c->args[0].u.i;
    }
    return read_part(f, n, line);
}

static MpValue file_read(const MpCall *c) { return read_method(c, 0); }
static MpValue file_readline(const MpCall *c) { return read_method(c, 1); }

MpValue mp_file_next(MpValue file)
{
    MpFile *f = (MpFile *)file.u.p;
    if (!check_file(f, F_READ) || f->pos >= f->size) return mp_none();
    return read_part(f, -1, 1);
}

static MpValue file_readlines(const MpCall *c)
{
    MpFile *f = method_file(c, 0, 1, F_READ);
    MpValue list, line;
    uint16_t start;
    mp_int_t hint = 0;
    if (!f) return mp_none();
    if (c->nargs) {
        if (c->args[0].type != MP_INT) return file_error(MP_EXC_TYPE_ERROR, "expected int");
        hint = c->args[0].u.i;
    }
    start = f->pos;
    list = mp_list_new(4);
    if (list.type != MP_LIST) return mp_none();
    while (f->pos < f->size) {
        line = read_part(f, -1, 1);
        if (mp_error || mp_list_append(list, line)) {
            mp_release(line); mp_release(list); return mp_none();
        }
        mp_release(line);
        if (hint > 0 && (mp_int_t)(f->pos - start) > hint) break;
    }
    return list;
}

static MpValue file_write(const MpCall *c)
{
    MpFile *f = method_file(c, 1, 1, F_WRITE);
    MpStr *s;
    uint16_t pos, count, i;
    int err;
    if (!f) return mp_none();
    if (c->args[0].type != ((f->flags & F_BINARY) ? MP_BYTES : MP_STR))
        return file_error(MP_EXC_TYPE_ERROR, "wrong file data type");
    s = (MpStr *)c->args[0].u.p;
    if (!s->len) return mp_int(0);
    count = s->len;
    if (!(f->flags & F_BINARY)) {
        if (!mp_utf8_valid((const uint8_t *)s->buf, s->len))
            return file_error(MP_EXC_VALUE_ERROR, "invalid UTF-8");
        for (i = 0; i < s->len; i++) {
            if (((uint8_t)s->buf[i] & 0xc0u) == 0x80u) count--;
        }
    }
    pos = (f->flags & F_APPEND) ? f->size : f->pos;
    if ((uint32_t)pos + s->len > 65535UL) return mp_os_error(27);
    err = mp_store_ready();
    if (!err) err = mp_store_write(f->slot, pos, (const uint8_t *)s->buf, s->len);
    if (!err && pos + s->len > f->size) err = mp_store_commit();
    if (err) return mp_os_error(err);
    f->pos = pos + s->len;
    if (f->pos > f->size) f->size = f->pos;
    return mp_int(count);
}

static MpValue file_seek(const MpCall *c)
{
    MpFile *f = method_file(c, 1, 2, 0);
    mp_int_t offset, whence, base;
    if (!f) return mp_none();
    if (c->args[0].type != MP_INT || (c->nargs == 2 && c->args[1].type != MP_INT))
        return file_error(MP_EXC_TYPE_ERROR, "expected int");
    offset = c->args[0].u.i;
    whence = c->nargs == 2 ? c->args[1].u.i : 0;
    if (whence < 0 || whence > 2) return mp_os_error(22);
    base = whence == 2 ? f->size : (whence ? f->pos : 0);
    if (offset < -base || offset > 65535L - base) return mp_os_error(22);
    f->pos = (uint16_t)(base + offset);
    return mp_int(f->pos);
}

static MpValue file_tell(const MpCall *c)
{
    MpFile *f = method_file(c, 0, 0, 0);
    if (!f) return mp_none();
    return mp_int(f->pos);
}

static MpValue file_truncate(const MpCall *c)
{
    MpFile *f = method_file(c, 0, 1, F_WRITE);
    mp_int_t n;
    int err;
    if (!f) return mp_none();
    if (c->nargs && c->args[0].type != MP_INT) return file_error(MP_EXC_TYPE_ERROR, "expected int");
    n = c->nargs ? c->args[0].u.i : f->pos;
    if (n < 0 || n > 65535L) return mp_os_error(22);
    if (n != f->size) {
        err = mp_store_ready();
        if (!err) err = mp_store_resize(f->slot, (uint16_t)n);
        if (!err) err = mp_store_commit();
        if (err) return mp_os_error(err);
        f->size = (uint16_t)n;
    }
    return mp_int(n);
}

static MpValue file_flush(const MpCall *c)
{
    method_file(c, 0, 0, 0);
    return mp_none();
}

static MpValue file_close(const MpCall *c)
{
    if (c->nargs || c->nkw) return file_error(MP_EXC_TYPE_ERROR, "close takes no arguments");
    mp_file_close(c->self);
    return mp_none();
}

static const struct { const char *name; MpNativeFn fn; } file_methods[] = {
    { "read", file_read }, { "readline", file_readline }, { "readlines", file_readlines },
    { "write", file_write }, { "seek", file_seek }, { "tell", file_tell },
    { "truncate", file_truncate }, { "flush", file_flush }, { "close", file_close }
};

MpNativeFn mp_file_method(const char *name)
{
    uint8_t i;
    for (i = 0; i < sizeof(file_methods) / sizeof(file_methods[0]); i++) {
        if (same(name, file_methods[i].name)) return file_methods[i].fn;
    }
    return NULL;
}
#endif
