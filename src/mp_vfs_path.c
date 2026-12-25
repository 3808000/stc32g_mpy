/*
 * Logical VFS paths, working directory and os.* wrappers for the
 * STC32G144K246 MicroPython-compatible firmware.
 *
 * The storage backend is a flat table of up to 16 named entries addressed by
 * slot.  This layer builds a small logical directory tree on top of that:
 *
 *   - the root directory is implicit and is named "/"
 *   - a directory is a zero-length entry whose stored name ends with '/'
 *   - a regular file is stored using its full path without a leading '/'
 *   - cwd is kept as a normalized path without a leading '/' ("" is root)
 *   - full stored paths are limited to 23 bytes (a directory path therefore
 *     has at most 22 bytes before the trailing '/' marker)
 *
 * The backend's RAM directory is loaded by mp_store_ready() at the start of
 * every operation and persisted once with mp_store_commit() after mutations.
 */
#include "mp_vfs.h"

#if MP_ENABLE_VFS
#include "mp_ast.h"

static MpValue path_bad_args(void)
{
    mp_exc_set(MP_EXC_TYPE_ERROR, 0, "invalid filesystem arguments");
    return mp_none();
}

#define PATH_MAX_NAME       23u
#define PATH_SLOTS          16u
#define PATH_KIND_FILE      0u
#define PATH_KIND_DIR       1u

#define PATH_MODE_FILE      0x81FFL
#define PATH_MODE_DIR       0x41FFL
#define PATH_TYPE_FILE      0x8000L
#define PATH_TYPE_DIR       0x4000L

#define PATH_E_NOENT        2
#define PATH_E_NOMEM        12
#define PATH_E_BUSY         16
#define PATH_E_EXIST        17
#define PATH_E_NOTDIR       20
#define PATH_E_ISDIR        21
#define PATH_E_INVAL        22
#define PATH_E_NAMETOOLONG  36
#define PATH_E_NOTEMPTY     39

#if (MP_FS_BACKEND == MP_FS_W25Q64)
#define PATH_BLOCK_SIZE     4096u
#else
#define PATH_BLOCK_SIZE     512u
#endif

/* Normalized cwd, relative to root, no leading or trailing '/'. */
static char path_cwd[PATH_MAX_NAME + 1u];

static uint16_t path_slen(const char *s)
{
    uint16_t n = 0;

    if (s == NULL) {
        return 0;
    }
    while (s[n] != '\0') {
        n++;
    }
    return n;
}

static int path_same(const char *a, const char *b)
{
    uint16_t i = 0;

    if (a == NULL || b == NULL) {
        return 0;
    }
    while (a[i] != '\0' && a[i] == b[i]) {
        i++;
    }
    return a[i] == b[i];
}

/* Compare names after ignoring one optional trailing '/' marker. */
static int path_base_same(const char *a, const char *b)
{
    uint16_t alen;
    uint16_t blen;
    uint16_t i;

    alen = path_slen(a);
    blen = path_slen(b);
    if (alen > 0u && a[alen - 1u] == '/') {
        alen--;
    }
    if (blen > 0u && b[blen - 1u] == '/') {
        blen--;
    }
    if (alen != blen) {
        return 0;
    }
    for (i = 0; i < alen; i++) {
        if ((uint8_t)a[i] != (uint8_t)b[i]) {
            return 0;
        }
    }
    return 1;
}

static int path_has_prefix(const char *s, const char *pre, uint16_t plen)
{
    uint16_t i;

    for (i = 0; i < plen; i++) {
        if ((uint8_t)s[i] != (uint8_t)pre[i]) {
            return 0;
        }
    }
    return 1;
}

/* Find an exact stored entry name.  Returns 0 found, 2 not found, or a
 * backend errno. */
static int store_find(const char *name, uint8_t *slot, uint16_t *size)
{
    char nm[PATH_MAX_NAME + 1u];
    uint16_t i;
    uint16_t sz;
    int r;

    for (i = 0; i < PATH_SLOTS; i++) {
        sz = 0;
        nm[0] = '\0';
        r = mp_store_entry((uint8_t)i, nm, &sz);
        if (r == PATH_E_NOENT) {
            continue;
        }
        if (r != 0) {
            return r;
        }
        nm[PATH_MAX_NAME] = '\0';
        if (path_same(nm, name)) {
            *slot = (uint8_t)i;
            if (size != NULL) {
                *size = sz;
            }
            return 0;
        }
    }
    return PATH_E_NOENT;
}

/* Report whether an intermediate path component is an existing non-directory
 * file.  Missing intermediate components simply yield ENOENT. */
static int path_check_ancestors(const char *rel)
{
    char pbuf[PATH_MAX_NAME + 1u];
    uint8_t slot;
    uint16_t sz;
    uint16_t n;
    uint16_t i;
    uint16_t j;
    int r;

    n = path_slen(rel);
    for (i = 0u; i < n; i++) {
        if (rel[i] != '/' || i == 0u) {
            continue;
        }
        for (j = 0u; j < i; j++) {
            pbuf[j] = rel[j];
        }
        pbuf[i] = '/';
        pbuf[i + 1u] = '\0';
        sz = 0u;
        r = store_find(pbuf, &slot, &sz);
        if (r == 0) {
            continue;
        }
        if (r != PATH_E_NOENT) {
            return r;
        }
        pbuf[i] = '\0';
        r = store_find(pbuf, &slot, &sz);
        if (r == 0) {
            return PATH_E_NOTDIR;
        }
        if (r != PATH_E_NOENT) {
            return r;
        }
        return PATH_E_NOENT;
    }
    return 0;
}

/* True when cwd is rel itself or lies below rel. */
static int path_cwd_is_under(const char *rel)
{
    uint16_t rlen;
    uint16_t clen;
    uint16_t i;

    rlen = path_slen(rel);
    clen = path_slen(path_cwd);
    if (rlen == 0u) {
        return 1;
    }
    if (clen < rlen) {
        return 0;
    }
    for (i = 0u; i < rlen; i++) {
        if ((uint8_t)path_cwd[i] != (uint8_t)rel[i]) {
            return 0;
        }
    }
    if (clen == rlen) {
        return 1;
    }
    return path_cwd[rlen] == '/';
}

/* Keep cwd valid when a directory containing it is renamed. */
static void path_cwd_replace(const char *oldrel, const char *newrel)
{
    char buf[PATH_MAX_NAME + 1u];
    uint16_t oldlen;
    uint16_t newlen;
    uint16_t clen;
    uint16_t total;
    uint16_t i;

    if (!path_cwd_is_under(oldrel)) {
        return;
    }
    oldlen = path_slen(oldrel);
    newlen = path_slen(newrel);
    clen = path_slen(path_cwd);
    if (oldlen == 0u || clen < oldlen || newlen > PATH_MAX_NAME) {
        return;
    }
    total = (uint16_t)(newlen + (clen - oldlen));
    if (total > PATH_MAX_NAME) {
        return;
    }
    for (i = 0u; i < newlen; i++) {
        buf[i] = newrel[i];
    }
    for (i = oldlen; i < clen; i++) {
        buf[newlen + (i - oldlen)] = path_cwd[i];
    }
    buf[total] = '\0';
    for (i = 0u; i <= total; i++) {
        path_cwd[i] = buf[i];
    }
}

/* Resolve a normalized relative path.  Trailing-slash form requires a
 * directory and reports ENOTDIR when only a regular file exists. */
static int path_lookup(const char *rel, uint8_t dir_form,
                       uint8_t *kind, uint8_t *slot, uint16_t *size)
{
    char dname[PATH_MAX_NAME + 1u];
    uint16_t i;
    uint16_t n;
    uint16_t dsz;
    int r;

    if (rel[0] == '\0') {
        *kind = PATH_KIND_DIR;
        *slot = 0xFFu;
        *size = 0u;
        return 0;
    }
    if (!dir_form) {
        r = store_find(rel, slot, size);
        if (r == 0) {
            *kind = PATH_KIND_FILE;
            return 0;
        }
        if (r != PATH_E_NOENT) {
            return r;
        }
    }
    n = path_slen(rel);
    if (n < PATH_MAX_NAME) {
        for (i = 0; i < n; i++) {
            dname[i] = rel[i];
        }
        dname[n] = '/';
        dname[n + 1u] = '\0';
        dsz = 0;
        r = store_find(dname, slot, &dsz);
        if (r == 0) {
            /* Nonempty legacy names ending in '/' are not directory markers. */
            if (dsz != 0u) return PATH_E_NOTDIR;
            *kind = PATH_KIND_DIR;
            *size = 0u;
            return 0;
        }
        if (r != PATH_E_NOENT) {
            return r;
        }
    }
    if (dir_form) {
        r = store_find(rel, slot, size);
        if (r == 0) {
            return PATH_E_NOTDIR;
        }
        if (r != PATH_E_NOENT) {
            return r;
        }
        r = path_check_ancestors(rel);
        if (r != 0) {
            return r;
        }
        if (n >= PATH_MAX_NAME) {
            return PATH_E_NAMETOOLONG;
        }
        return PATH_E_NOENT;
    }
    r = path_check_ancestors(rel);
    if (r != 0) {
        return r;
    }
    return PATH_E_NOENT;
}

/* Ensure every parent component of a normalized relative path exists and is
 * a directory.  Returns 0, ENOENT, ENOTDIR or a backend errno. */
static int path_parent_ok(const char *rel)
{
    char pbuf[PATH_MAX_NAME + 1u];
    uint16_t n;
    uint16_t i;
    uint16_t k;
    uint8_t kind;
    uint8_t slot;
    uint16_t sz;
    int r;

    n = path_slen(rel);
    if (n == 0u) {
        return 0;
    }
    i = n;
    while (i > 0u && rel[i - 1u] != '/') {
        i--;
    }
    if (i == 0u) {
        return 0;   /* parent is root */
    }
    i--;            /* drop the '/' */
    if (i == 0u) {
        return 0;   /* normalized paths have no leading '/' */
    }
    if (i > PATH_MAX_NAME) {
        return PATH_E_NAMETOOLONG;
    }
    for (k = 0; k < i; k++) {
        pbuf[k] = rel[k];
    }
    pbuf[i] = '\0';
    r = path_lookup(pbuf, 0u, &kind, &slot, &sz);
    if (r != 0) {
        return r;
    }
    if (kind != PATH_KIND_DIR) {
        return PATH_E_NOTDIR;
    }
    return 0;
}

/* Check whether either a file or directory entry with the same logical base
 * name already exists.  Returns 1 on conflict, 0 if free, or a backend errno. */
static int path_conflict_exists(const char *rel, uint8_t ignore_slot)
{
    char nm[PATH_MAX_NAME + 1u];
    uint16_t i;
    uint16_t sz;
    int r;

    for (i = 0; i < PATH_SLOTS; i++) {
        if ((uint8_t)i == ignore_slot) {
            continue;
        }
        sz = 0;
        nm[0] = '\0';
        r = mp_store_entry((uint8_t)i, nm, &sz);
        if (r == PATH_E_NOENT) {
            continue;
        }
        if (r != 0) {
            return r;
        }
        nm[PATH_MAX_NAME] = '\0';
        if (path_base_same(nm, rel)) {
            return 1;
        }
    }
    return 0;
}

/* Normalize a Python path value relative to cwd.  Output is the stored
 * relative path without leading/trailing slash; dir_form is set when the
 * path syntactically refers to a directory or when it is empty/cwd. */
static int path_norm(MpValue v, char *out, uint8_t *dir_form)
{
    MpStr *ps;
    const char *src;
    uint16_t len;
    uint16_t i;
    uint16_t j;
    uint16_t k;
    uint16_t out_len;
    uint16_t clen;
    uint8_t slash_end;
    uint8_t dot_end;
    uint8_t forced;

    if (v.type != MP_STR || v.u.p == NULL) {
        return PATH_E_INVAL;
    }
    ps = (MpStr *)v.u.p;
    src = ps->buf;
    len = ps->len;
    for (i = 0; i < len; i++) {
        if (src[i] == '\0') {
            return PATH_E_INVAL;
        }
    }
    if (len == 0u) {
        out_len = path_slen(path_cwd);
        for (i = 0; i < out_len; i++) {
            out[i] = path_cwd[i];
        }
        out[out_len] = '\0';
        *dir_form = 1u;
        return 0;
    }
    slash_end = (src[len - 1u] == '/') ? 1u : 0u;
    dot_end = 0u;
    if (src[0] == '/') {
        out_len = 0u;
    } else {
        out_len = path_slen(path_cwd);
        for (i = 0; i < out_len; i++) {
            out[i] = path_cwd[i];
        }
    }
    i = 0u;
    while (i < len) {
        while (i < len && src[i] == '/') {
            i++;
        }
        if (i >= len) {
            break;
        }
        j = i;
        while (j < len && src[j] != '/') {
            j++;
        }
        clen = (uint16_t)(j - i);
        if (clen == 1u && src[i] == '.') {
            if (j == len) {
                dot_end = 1u;
            }
        } else if (clen == 2u && src[i] == '.' && src[i + 1u] == '.') {
            while (out_len > 0u && out[out_len - 1u] != '/') {
                out_len--;
            }
            if (out_len > 0u) {
                out_len--;
            }
            if (j == len) {
                dot_end = 1u;
            }
        } else {
            if (out_len > 0u) {
                if ((uint32_t)out_len + 1u + (uint32_t)clen >
                    (uint32_t)PATH_MAX_NAME) {
                    return PATH_E_NAMETOOLONG;
                }
                out[out_len++] = '/';
            } else if (clen > PATH_MAX_NAME) {
                return PATH_E_NAMETOOLONG;
            }
            for (k = 0; k < clen; k++) {
                out[out_len++] = src[i + k];
            }
        }
        i = j;
    }
    out[out_len] = '\0';
    forced = (slash_end || dot_end || out_len == 0u) ? 1u : 0u;
    if (forced && out_len >= PATH_MAX_NAME) {
        return PATH_E_NAMETOOLONG;
    }
    *dir_form = forced;
    return 0;
}

/* Normalize an optional positional path argument; missing means cwd. */
static int path_arg_norm(const MpCall *c, uint16_t idx,
                         char *rel, uint8_t *dir_form)
{
    uint16_t n;
    uint16_t i;

    if (c->nargs <= idx) {
        n = path_slen(path_cwd);
        for (i = 0; i < n; i++) {
            rel[i] = path_cwd[i];
        }
        rel[n] = '\0';
        *dir_form = 1u;
        return 0;
    }
    return path_norm(c->args[idx], rel, dir_form);
}

/* Turn a stored name under oldpre into its renamed form.  Returns 1 if the
 * name was affected, 0 if not, or ENAMETOOLONG when the new name is too long. */
static int path_build_renamed(const char *name,
                              const char *oldpre, uint16_t oldlen,
                              const char *newpre, uint16_t newlen,
                              char *out)
{
    uint16_t nlen;
    uint16_t slen;
    uint16_t i;

    if (!path_has_prefix(name, oldpre, oldlen)) {
        return 0;
    }
    nlen = path_slen(name);
    slen = (uint16_t)(nlen - oldlen);
    if ((uint32_t)newlen + (uint32_t)slen > (uint32_t)PATH_MAX_NAME) {
        return PATH_E_NAMETOOLONG;
    }
    for (i = 0; i < newlen; i++) {
        out[i] = newpre[i];
    }
    for (i = 0; i < slen; i++) {
        out[newlen + i] = name[oldlen + i];
    }
    out[newlen + slen] = '\0';
    return 1;
}

void mp_path_reset(void)
{
    path_cwd[0] = '\0';
}

int mp_path_open(MpValue path, char mode, uint8_t *slot, uint16_t *size)
{
    char rel[PATH_MAX_NAME + 1u];
    char sname[PATH_MAX_NAME + 1u];
    uint8_t dir_form;
    uint8_t kind;
    uint8_t s;
    uint16_t sz;
    uint16_t i;
    int r;

    if (slot == NULL || size == NULL) {
        return PATH_E_INVAL;
    }
    r = mp_store_ready();
    if (r != 0) {
        return r;
    }
    if (mode != 'r' && mode != 'w' && mode != 'a' && mode != 'x') {
        return PATH_E_INVAL;
    }
    r = path_norm(path, rel, &dir_form);
    if (r != 0) {
        return r;
    }
    r = path_lookup(rel, dir_form, &kind, &s, &sz);
    if (r != 0 && r != PATH_E_NOENT) {
        return r;
    }
    if (r == 0) {
        if (mode == 'x') {
            return PATH_E_EXIST;
        }
        if (kind == PATH_KIND_DIR) {
            return PATH_E_ISDIR;
        }
        if (mode == 'r') {
            if (mp_vfs_writing(s)) {
                return PATH_E_BUSY;
            }
            *slot = s;
            *size = sz;
            return 0;
        }
        /* Existing file opened for append or truncate: no other open handle
         * may reference the slot because resize/append changes its state. */
        if (mp_vfs_busy(s)) {
            return PATH_E_BUSY;
        }
        if (mode == 'w') {
            r = mp_store_resize(s, 0u);
            if (r != 0) {
                return r;
            }
            r = mp_store_commit();
            if (r != 0) {
                return r;
            }
            sz = 0u;
        }
        *slot = s;
        *size = sz;
        return 0;
    }

    /* Not found. */
    if (mode == 'r') {
        return PATH_E_NOENT;
    }
    if (dir_form) {
        return PATH_E_ISDIR;
    }
    r = path_parent_ok(rel);
    if (r != 0) {
        return r;
    }
    for (i = 0; i < PATH_MAX_NAME && rel[i] != '\0'; i++) {
        sname[i] = rel[i];
    }
    sname[i] = '\0';
    if (sname[0] == '\0') {
        return PATH_E_INVAL;
    }
    r = path_conflict_exists(rel, 0xFFu);
    if (r == 1) {
        return PATH_E_EXIST;
    }
    if (r != 0) {
        return r;
    }
    r = mp_store_create(sname, &s);
    if (r != 0) {
        return r;
    }
    r = mp_store_commit();
    if (r != 0) {
        (void)mp_store_remove(s);
        return r;
    }
    *slot = s;
    *size = 0u;
    return 0;
}

static MpValue path_make_stat(uint16_t mode, uint16_t size)
{
    MpValue tv;
    MpTuple *tp;

    tv = mp_tuple_new(10u);
    if (tv.type != MP_TUPLE) {
        return mp_os_error(PATH_E_NOMEM);
    }
    tp = (MpTuple *)tv.u.p;
    tp->items[0] = mp_int((mp_int_t)mode);
    tp->items[1] = mp_int(0);      /* ino */
    tp->items[2] = mp_int(0);      /* dev */
    tp->items[3] = mp_int(1);      /* nlink */
    tp->items[4] = mp_int(0);      /* uid */
    tp->items[5] = mp_int(0);      /* gid */
    tp->items[6] = mp_int((mp_int_t)size);
    tp->items[7] = mp_int(0);      /* atime */
    tp->items[8] = mp_int(0);      /* mtime */
    tp->items[9] = mp_int(0);      /* ctime */
    return tv;
}

static MpValue path_make_statvfs(uint16_t blocks, uint16_t free_blocks,
                                 uint16_t free_slots)
{
    MpValue tv;
    MpTuple *tp;

    tv = mp_tuple_new(10u);
    if (tv.type != MP_TUPLE) {
        return mp_os_error(PATH_E_NOMEM);
    }
    tp = (MpTuple *)tv.u.p;
    tp->items[0] = mp_int((mp_int_t)PATH_BLOCK_SIZE);
    tp->items[1] = mp_int((mp_int_t)PATH_BLOCK_SIZE);
    tp->items[2] = mp_int((mp_int_t)blocks);
    tp->items[3] = mp_int((mp_int_t)free_blocks);
    tp->items[4] = mp_int((mp_int_t)free_blocks);
    tp->items[5] = mp_int((mp_int_t)PATH_SLOTS);
    tp->items[6] = mp_int((mp_int_t)free_slots);
    tp->items[7] = mp_int((mp_int_t)free_slots);
    tp->items[8] = mp_int(0);
    tp->items[9] = mp_int((mp_int_t)PATH_MAX_NAME);
    return tv;
}

static MpValue path_list_common(const MpCall *c, int ilist)
{
    char rel[PATH_MAX_NAME + 1u];
    char prefix[PATH_MAX_NAME + 1u];
    char nm[PATH_MAX_NAME + 1u];
    char bname[PATH_MAX_NAME + 1u];
    uint8_t dir_form;
    uint8_t kind;
    uint8_t slot;
    uint8_t is_dir;
    uint16_t sz;
    uint16_t i;
    uint16_t j;
    uint16_t plen;
    uint16_t rlen;
    uint16_t namelen;
    uint16_t blen;
    uint16_t sizev;
    const char *rem;
    MpValue list;
    MpValue sv;
    MpValue tv;
    MpTuple *tp;
    int r;

    r = mp_store_ready();
    if (r != 0) {
        return mp_os_error(r);
    }
    if (c->nargs > 1u || c->nkw) return path_bad_args();
    r = path_arg_norm(c, 0u, rel, &dir_form);
    if (r != 0) {
        return mp_os_error(r);
    }
    r = path_lookup(rel, dir_form, &kind, &slot, &sz);
    if (r != 0) {
        return mp_os_error(r);
    }
    if (kind != PATH_KIND_DIR) {
        return mp_os_error(PATH_E_NOTDIR);
    }

    plen = path_slen(rel);
    if (plen > 0u) {
        if (plen + 1u > PATH_MAX_NAME) {
            return mp_os_error(PATH_E_NAMETOOLONG);
        }
        for (i = 0; i < plen; i++) {
            prefix[i] = rel[i];
        }
        prefix[plen] = '/';
        plen++;
        prefix[plen] = '\0';
    } else {
        prefix[0] = '\0';
    }

    list = mp_list_new(4u);
    if (list.type != MP_LIST) {
        return mp_os_error(PATH_E_NOMEM);
    }
    for (i = 0; i < PATH_SLOTS; i++) {
        sz = 0;
        nm[0] = '\0';
        r = mp_store_entry((uint8_t)i, nm, &sz);
        if (r == PATH_E_NOENT) {
            continue;
        }
        if (r != 0) {
            mp_release(list);
            return mp_os_error(r);
        }
        nm[PATH_MAX_NAME] = '\0';
        rlen = path_slen(nm);
        if (plen > 0u) {
            if (rlen <= plen) {
                continue;
            }
            if (!path_has_prefix(nm, prefix, plen)) {
                continue;
            }
        }
        rem = nm + plen;
        rlen = (uint16_t)(rlen - plen);
        if (rlen == 0u) {
            continue;
        }
        is_dir = 0u;
        namelen = rlen;
        if (rem[namelen - 1u] == '/') {
            if (sz != 0u) continue;
            is_dir = 1u;
            namelen--;
            if (namelen == 0u) {
                continue;
            }
        }
        /* Only direct children: skip names containing another '/'. */
        for (j = 0; j < namelen; j++) {
            if (rem[j] == '/') {
                break;
            }
        }
        if (j != namelen) {
            continue;
        }
        /* Legacy conflict: if a regular file already uses this name, list it
         * once; the directory remains addressable with a trailing '/'. */
        if (is_dir) {
            blen = path_slen(nm);
            if (blen == 0u) {
                continue;
            }
            blen--;
            for (j = 0; j < blen; j++) {
                bname[j] = nm[j];
            }
            bname[blen] = '\0';
            r = store_find(bname, &slot, &sz);
            if (r == 0) {
                continue;
            }
            if (r != PATH_E_NOENT) {
                mp_release(list);
                return mp_os_error(r);
            }
        }
        sv = mp_str_new(rem, namelen);
        if (sv.type != MP_STR) {
            mp_release(list);
            return mp_os_error(PATH_E_NOMEM);
        }
        if (!ilist) {
            if (mp_list_append(list, sv) != 0) {
                mp_release(sv);
                mp_release(list);
                return mp_os_error(PATH_E_NOMEM);
            }
            mp_release(sv);
        } else {
            tv = mp_tuple_new(4u);
            if (tv.type != MP_TUPLE) {
                mp_release(sv);
                mp_release(list);
                return mp_os_error(PATH_E_NOMEM);
            }
            tp = (MpTuple *)tv.u.p;
            tp->items[0] = sv;     /* ownership moves into tuple */
            tp->items[1] = mp_int((mp_int_t)(is_dir ? PATH_TYPE_DIR
                                                        : PATH_TYPE_FILE));
            tp->items[2] = mp_int(0);
            sizev = is_dir ? 0u : sz;
            tp->items[3] = mp_int((mp_int_t)sizev);
            if (mp_list_append(list, tv) != 0) {
                mp_release(tv);
                mp_release(list);
                return mp_os_error(PATH_E_NOMEM);
            }
            mp_release(tv);
        }
    }
    return list;
}

MpValue mp_os_listdir(const MpCall *c)
{
    return path_list_common(c, 0);
}

MpValue mp_os_ilistdir(const MpCall *c)
{
    return path_list_common(c, 1);
}

MpValue mp_os_stat(const MpCall *c)
{
    char rel[PATH_MAX_NAME + 1u];
    uint8_t dir_form;
    uint8_t kind;
    uint8_t slot;
    uint16_t sz;
    int r;

    r = mp_store_ready();
    if (r != 0) {
        return mp_os_error(r);
    }
    if (c->nargs != 1u || c->nkw) return path_bad_args();
    r = path_norm(c->args[0], rel, &dir_form);
    if (r != 0) {
        return mp_os_error(r);
    }
    r = path_lookup(rel, dir_form, &kind, &slot, &sz);
    if (r != 0) {
        return mp_os_error(r);
    }
    if (kind == PATH_KIND_DIR) {
        return path_make_stat((uint16_t)PATH_MODE_DIR, 0u);
    }
    return path_make_stat((uint16_t)PATH_MODE_FILE, sz);
}

MpValue mp_os_statvfs(const MpCall *c)
{
    char rel[PATH_MAX_NAME + 1u];
    uint8_t dir_form;
    uint8_t kind;
    uint8_t slot;
    uint16_t sz;
    uint16_t blocks;
    uint16_t free_blocks;
    uint16_t free_slots;
    int r;

    r = mp_store_ready();
    if (r != 0) {
        return mp_os_error(r);
    }
    if (c->nargs > 1u || c->nkw) return path_bad_args();
    r = path_arg_norm(c, 0u, rel, &dir_form);
    if (r != 0) {
        return mp_os_error(r);
    }
    r = path_lookup(rel, dir_form, &kind, &slot, &sz);
    if (r != 0) {
        return mp_os_error(r);
    }
    blocks = 0u;
    free_blocks = 0u;
    free_slots = 0u;
    mp_store_space(&blocks, &free_blocks, &free_slots);
    return path_make_statvfs(blocks, free_blocks, free_slots);
}

MpValue mp_os_getcwd(const MpCall *c)
{
    char buf[PATH_MAX_NAME + 2u];
    uint16_t n;
    uint16_t i;
    MpValue rv;
    int r;

    if (c->nargs || c->nkw) return path_bad_args();
    r = mp_store_ready();
    if (r != 0) {
        return mp_os_error(r);
    }
    n = 0u;
    buf[n++] = '/';
    for (i = 0; path_cwd[i] != '\0'; i++) {
        buf[n++] = path_cwd[i];
    }
    rv = mp_str_new(buf, n);
    if (rv.type != MP_STR) {
        return mp_os_error(PATH_E_NOMEM);
    }
    return rv;
}

MpValue mp_os_chdir(const MpCall *c)
{
    char rel[PATH_MAX_NAME + 1u];
    uint8_t dir_form;
    uint8_t kind;
    uint8_t slot;
    uint16_t sz;
    uint16_t n;
    uint16_t i;
    int r;

    r = mp_store_ready();
    if (r != 0) {
        return mp_os_error(r);
    }
    if (c->nargs != 1u || c->nkw) return path_bad_args();
    r = path_norm(c->args[0], rel, &dir_form);
    if (r != 0) {
        return mp_os_error(r);
    }
    r = path_lookup(rel, dir_form, &kind, &slot, &sz);
    if (r != 0) {
        return mp_os_error(r);
    }
    if (kind != PATH_KIND_DIR) {
        return mp_os_error(PATH_E_NOTDIR);
    }
    n = path_slen(rel);
    if (n > PATH_MAX_NAME) {
        return mp_os_error(PATH_E_NAMETOOLONG);
    }
    for (i = 0; i <= n; i++) {
        path_cwd[i] = rel[i];
    }
    return mp_none();
}

MpValue mp_os_mkdir(const MpCall *c)
{
    char rel[PATH_MAX_NAME + 1u];
    char dname[PATH_MAX_NAME + 1u];
    uint8_t dir_form;
    uint8_t kind;
    uint8_t slot;
    uint16_t sz;
    uint16_t n;
    uint16_t i;
    int r;

    r = mp_store_ready();
    if (r != 0) {
        return mp_os_error(r);
    }
    if (c->nargs != 1u || c->nkw) return path_bad_args();
    r = path_norm(c->args[0], rel, &dir_form);
    if (r != 0) {
        return mp_os_error(r);
    }
    if (rel[0] == '\0') {
        return mp_os_error(PATH_E_EXIST);
    }
    r = path_lookup(rel, 0u, &kind, &slot, &sz);
    if (r == 0) {
        return mp_os_error(PATH_E_EXIST);
    }
    if (r != PATH_E_NOENT) {
        return mp_os_error(r);
    }
    n = path_slen(rel);
    if (n >= PATH_MAX_NAME) {
        return mp_os_error(PATH_E_NAMETOOLONG);
    }
    r = path_parent_ok(rel);
    if (r != 0) {
        return mp_os_error(r);
    }
    for (i = 0; i < n; i++) {
        dname[i] = rel[i];
    }
    dname[n] = '/';
    dname[n + 1u] = '\0';
    r = mp_store_create(dname, &slot);
    if (r != 0) {
        return mp_os_error(r);
    }
    r = mp_store_commit();
    if (r != 0) {
        (void)mp_store_remove(slot);
        return mp_os_error(r);
    }
    return mp_none();
}

MpValue mp_os_rmdir(const MpCall *c)
{
    char rel[PATH_MAX_NAME + 1u];
    char prefix[PATH_MAX_NAME + 1u];
    char nm[PATH_MAX_NAME + 1u];
    uint8_t dir_form;
    uint8_t kind;
    uint8_t slot;
    uint16_t sz;
    uint16_t n;
    uint16_t plen;
    uint16_t i;
    int r;

    r = mp_store_ready();
    if (r != 0) {
        return mp_os_error(r);
    }
    if (c->nargs != 1u || c->nkw) return path_bad_args();
    r = path_norm(c->args[0], rel, &dir_form);
    if (r != 0) {
        return mp_os_error(r);
    }
    if (rel[0] == '\0') {
        return mp_os_error(PATH_E_BUSY);
    }
    r = path_lookup(rel, dir_form, &kind, &slot, &sz);
    if (r != 0) {
        return mp_os_error(r);
    }
    if (kind != PATH_KIND_DIR) {
        return mp_os_error(PATH_E_NOTDIR);
    }
    if (mp_vfs_busy(slot)) {
        return mp_os_error(PATH_E_BUSY);
    }
    n = path_slen(rel);
    if (n + 1u > PATH_MAX_NAME) {
        return mp_os_error(PATH_E_NAMETOOLONG);
    }
    for (i = 0; i < n; i++) {
        prefix[i] = rel[i];
    }
    prefix[n] = '/';
    plen = (uint16_t)(n + 1u);
    prefix[plen] = '\0';
    for (i = 0; i < PATH_SLOTS; i++) {
        if ((uint8_t)i == slot) {
            continue;
        }
        sz = 0;
        nm[0] = '\0';
        r = mp_store_entry((uint8_t)i, nm, &sz);
        if (r == PATH_E_NOENT) {
            continue;
        }
        if (r != 0) {
            return mp_os_error(r);
        }
        nm[PATH_MAX_NAME] = '\0';
        if (path_has_prefix(nm, prefix, plen) &&
            path_slen(nm) > plen) {
            return mp_os_error(PATH_E_NOTEMPTY);
        }
    }
    if (path_cwd_is_under(rel)) {
        return mp_os_error(PATH_E_BUSY);
    }
    r = mp_store_remove(slot);
    if (r != 0) {
        return mp_os_error(r);
    }
    r = mp_store_commit();
    if (r != 0) {
        return mp_os_error(r);
    }
    return mp_none();
}

MpValue mp_os_rename(const MpCall *c)
{
    char oldrel[PATH_MAX_NAME + 1u];
    char newrel[PATH_MAX_NAME + 1u];
    char oldpre[PATH_MAX_NAME + 1u];
    char newpre[PATH_MAX_NAME + 1u];
    char nm[PATH_MAX_NAME + 1u];
    char nm2[PATH_MAX_NAME + 1u];
    char newname[PATH_MAX_NAME + 1u];
    char newname2[PATH_MAX_NAME + 1u];
    uint8_t olddf;
    uint8_t newdf;
    uint8_t kind;
    uint8_t slot;
    uint8_t isdir;
    uint16_t sz;
    uint16_t sz2;
    uint16_t oldlen;
    uint16_t newlen;
    uint16_t i;
    uint16_t j;
    int r;

    r = mp_store_ready();
    if (r != 0) {
        return mp_os_error(r);
    }
    if (c->nargs != 2u || c->nkw) return path_bad_args();
    r = path_norm(c->args[0], oldrel, &olddf);
    if (r != 0) {
        return mp_os_error(r);
    }
    r = path_norm(c->args[1], newrel, &newdf);
    if (r != 0) {
        return mp_os_error(r);
    }
    if (oldrel[0] == '\0') {
        return mp_os_error(PATH_E_INVAL);
    }
    r = path_lookup(oldrel, olddf, &kind, &slot, &sz);
    if (r != 0) {
        return mp_os_error(r);
    }
    isdir = (kind == PATH_KIND_DIR) ? 1u : 0u;
    if (!isdir && newdf) {
        return mp_os_error(PATH_E_NOTDIR);
    }
    if (newrel[0] == '\0') {
        return mp_os_error(PATH_E_EXIST);
    }
    if (path_same(oldrel, newrel)) {
        return mp_none();
    }

    if (!isdir) {
        if (mp_vfs_busy(slot)) {
            return mp_os_error(PATH_E_BUSY);
        }
        r = path_parent_ok(newrel);
        if (r != 0) {
            return mp_os_error(r);
        }
        r = path_conflict_exists(newrel, slot);
        if (r == 1) {
            return mp_os_error(PATH_E_EXIST);
        }
        if (r != 0) {
            return mp_os_error(r);
        }
        newlen = path_slen(newrel);
        if (newlen > PATH_MAX_NAME) {
            return mp_os_error(PATH_E_NAMETOOLONG);
        }
        for (i = 0; i <= newlen; i++) {
            newname[i] = newrel[i];
        }
        r = mp_store_rename(slot, newname);
        if (r != 0) {
            return mp_os_error(r);
        }
        r = mp_store_commit();
        if (r != 0) {
            return mp_os_error(r);
        }
        return mp_none();
    }

    /* Directory rename: rename the directory entry and all descendants. */
    oldlen = path_slen(oldrel);
    newlen = path_slen(newrel);
    if (newlen + 1u > PATH_MAX_NAME) {
        return mp_os_error(PATH_E_NAMETOOLONG);
    }
    for (i = 0; i < oldlen; i++) {
        oldpre[i] = oldrel[i];
    }
    oldpre[oldlen] = '/';
    oldlen++;
    oldpre[oldlen] = '\0';
    for (i = 0; i < newlen; i++) {
        newpre[i] = newrel[i];
    }
    newpre[newlen] = '/';
    newlen++;
    newpre[newlen] = '\0';
    if (path_has_prefix(newrel, oldpre, oldlen)) {
        return mp_os_error(PATH_E_INVAL);   /* move into own subtree */
    }
    r = path_parent_ok(newrel);
    if (r != 0) {
        return mp_os_error(r);
    }

    /* Preflight: length, busy slots and destination conflicts. */
    for (i = 0; i < PATH_SLOTS; i++) {
        sz = 0;
        nm[0] = '\0';
        r = mp_store_entry((uint8_t)i, nm, &sz);
        if (r == PATH_E_NOENT) {
            continue;
        }
        if (r != 0) {
            return mp_os_error(r);
        }
        nm[PATH_MAX_NAME] = '\0';
        r = path_build_renamed(nm, oldpre, oldlen, newpre, newlen, newname);
        if (r == 0) {
            continue;
        }
        if (r != 1) {
            return mp_os_error(r);
        }
        if (mp_vfs_busy((uint8_t)i)) {
            return mp_os_error(PATH_E_BUSY);
        }
        for (j = 0; j < PATH_SLOTS; j++) {
            if (j == i) {
                continue;
            }
            sz2 = 0;
            nm2[0] = '\0';
            r = mp_store_entry((uint8_t)j, nm2, &sz2);
            if (r == PATH_E_NOENT) {
                continue;
            }
            if (r != 0) {
                return mp_os_error(r);
            }
            nm2[PATH_MAX_NAME] = '\0';
            r = path_build_renamed(nm2, oldpre, oldlen,
                                   newpre, newlen, newname2);
            if (r == 1) {
                if (path_base_same(newname, newname2) ||
                    path_base_same(newname, nm2)) {
                    return mp_os_error(PATH_E_EXIST);
                }
            } else if (r == 0) {
                if (path_base_same(newname, nm2)) {
                    return mp_os_error(PATH_E_EXIST);
                }
            } else {
                return mp_os_error(r);
            }
        }
    }

    /* Apply all renames in RAM, then commit once. */
    for (i = 0; i < PATH_SLOTS; i++) {
        sz = 0;
        nm[0] = '\0';
        r = mp_store_entry((uint8_t)i, nm, &sz);
        if (r == PATH_E_NOENT) {
            continue;
        }
        if (r != 0) {
            return mp_os_error(r);
        }
        nm[PATH_MAX_NAME] = '\0';
        r = path_build_renamed(nm, oldpre, oldlen, newpre, newlen, newname);
        if (r == 0) {
            continue;
        }
        if (r != 1) {
            return mp_os_error(r);
        }
        r = mp_store_rename((uint8_t)i, newname);
        if (r != 0) {
            return mp_os_error(r);
        }
    }
    r = mp_store_commit();
    if (r != 0) {
        return mp_os_error(r);
    }
    path_cwd_replace(oldrel, newrel);
    return mp_none();
}

MpValue mp_os_remove(const MpCall *c)
{
    char rel[PATH_MAX_NAME + 1u];
    uint8_t dir_form;
    uint8_t kind;
    uint8_t slot;
    uint16_t sz;
    int r;

    r = mp_store_ready();
    if (r != 0) {
        return mp_os_error(r);
    }
    if (c->nargs != 1u || c->nkw) return path_bad_args();
    r = path_norm(c->args[0], rel, &dir_form);
    if (r != 0) {
        return mp_os_error(r);
    }
    if (rel[0] == '\0') {
        return mp_os_error(PATH_E_ISDIR);
    }
    r = path_lookup(rel, dir_form, &kind, &slot, &sz);
    if (r != 0) {
        return mp_os_error(r);
    }
    if (kind != PATH_KIND_FILE) {
        return mp_os_error(PATH_E_ISDIR);
    }
    if (mp_vfs_busy(slot)) {
        return mp_os_error(PATH_E_BUSY);
    }
    r = mp_store_remove(slot);
    if (r != 0) {
        return mp_os_error(r);
    }
    r = mp_store_commit();
    if (r != 0) {
        return mp_os_error(r);
    }
    return mp_none();
}

MpValue mp_os_sync(const MpCall *c)
{
    if (c->nargs || c->nkw) return path_bad_args();
    /* Writes commit the RAM directory on every operation; nothing is buffered. */
    return mp_none();
}

#endif /* MP_ENABLE_VFS */