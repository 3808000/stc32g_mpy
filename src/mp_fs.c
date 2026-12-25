/*
 * Filesystem backends for the STC32G144K246 MicroPython-compatible firmware.
 *
 * Selected at compile time by MP_FS_BACKEND in mpy_config.h:
 *   MP_FS_NONE     (0): filesystem disabled
 *   MP_FS_W25Q64   (1): external W25Q64, 16 fixed slots x 64 KiB
 *   MP_FS_INTERNAL (2): internal EEPROM/flash, 512-byte sectors, dynamic
 *                       contiguous allocation (default 16 KiB reserve)
 *
 * Both real backends expose the same Python API:
 *   import fs; fs.mount(); fs.list/read/write/remove()
 * and auto-run main.py at boot (mp_fs_boot).
 */
#include "mpy.h"
#include "mp_hal.h"

#if MP_ENABLE_VFS
#include "mp_vfs.h"

#define FS_VFS_ENOENT  2
#define FS_VFS_EIO     5
#define FS_VFS_ENOMEM  12
#define FS_VFS_EEXIST  17
#define FS_VFS_EINVAL  22
#define FS_VFS_EFBIG   27
#define FS_VFS_ENOSPC  28
#define FS_VFS_EROFS   30

#if (MP_FS_BACKEND == MP_FS_W25Q64) || (MP_FS_BACKEND == MP_FS_INTERNAL)
#ifndef MP_FS_PROBE
static int fs_vname(const char *nm, uint16_t *nl)
{
    uint16_t n = 0;
    if (nm == 0) return 0;
    while (nm[n]) {
        if (n >= 23u) return 0;
        n++;
    }
    if (n == 0u) return 0;
    *nl = n;
    return 1;
}

static void fs_vset_name(uint8_t *e, const char *nm, uint16_t nl)
{
    uint16_t i;
    for (i = 0; i < 24u; i++) e[i] = 0;
    for (i = 0; i < nl && i < 23u; i++) e[i] = (uint8_t)nm[i];
}
#endif

static void fs_vget_name(const uint8_t *e, char *name)
{
    uint16_t i;
    for (i = 0; i < 24u; i++) name[i] = 0;
    for (i = 0; i < 23u && e[i] != 0; i++) name[i] = (char)e[i];
}
#endif
#endif

#define FS_FILES 16u

static MpValue fs_err(const char *m) { mp_error_set(m); return mp_none(); }

#if MP_FS_BACKEND != MP_FS_NONE
static int fs_name(MpValue v, const char **s, uint16_t *n)
{
    if (v.type != MP_STR || !v.u.p) return 0;
    *s = ((const MpStr *)v.u.p)->buf;
    *n = ((const MpStr *)v.u.p)->len;
    return 1;
}
#endif

#if (MP_FS_BACKEND == MP_FS_W25Q64)

/*
 * Minimal W25Q64 flat filesystem: 16 fixed slots x 64 KiB.
 * sector 0: 8-byte magic "W25FS1\0\0" + 16 x 32-byte entries
 *   entry: name[24], size_hi, size_lo, used, reserved[5]
 *   slot i data starts at sector 1 + i*16 (16 sectors = 64 KiB)
 */
#define FS_SEC        4096UL
#define FS_DIR_LEN    520u
#define FS_SPAN       16u
#define FS_SPI_ID     2u    /* hardware SPI2 channel 4 */
#define FS_SCK        67u   /* P8.3 / SCLK2 */
#define FS_MOSI       65u   /* P8.1 / MOSI2 */
#define FS_MISO       66u   /* P8.2 / MISO2 */
#define FS_CS         52u   /* P6.4 / GPIO chip select */

static uint8_t fs_up;
static uint8_t fs_cs;
static uint8_t fs_dir[FS_DIR_LEN];

static uint8_t *fs_ent(uint8_t i) { return &fs_dir[8u + (uint16_t)i * 32u]; }

/* --- W25Q64 ------------------------------------------------------------- */
static void w25_cs(uint8_t v) { mp_hal_gpio_write(fs_cs, v); }

static uint8_t w25_x(uint8_t b)
{
    uint8_t r = 0xFF;
    mp_hal_spi_transfer(FS_SPI_ID, &b, &r, 1);
    return r;
}

static int w25_ready(void)
{
    uint32_t t = 200000UL;
    while (1) {
        uint8_t s;
        w25_cs(0); w25_x(0x05); s = w25_x(0xFF); w25_cs(1);
        if (!(s & 1u)) return 1;
        if (--t == 0u) return 0;
    }
}

static void w25_addr(uint8_t cmd, uint32_t a)
{
    w25_cs(0); w25_x(cmd);
    w25_x((uint8_t)(a >> 16)); w25_x((uint8_t)(a >> 8)); w25_x((uint8_t)a);
}

static void w25_wren(void) { w25_cs(0); w25_x(0x06); w25_cs(1); }

static uint32_t w25_id(void)
{
    uint32_t id;
    uint8_t m, t, c;

    w25_cs(0);
    w25_x(0x9F);
    m = w25_x(0xFF);
    t = w25_x(0xFF);
    c = w25_x(0xFF);
    w25_cs(1);
    id = ((uint32_t)m << 16) | ((uint32_t)t << 8) | (uint32_t)c;
    return id;
}

static void w25_read(uint32_t a, uint8_t *b, uint16_t n)
{
    uint16_t i;
    w25_addr(0x03, a);
    for (i = 0; i < n; i++) b[i] = w25_x(0xFF);
    w25_cs(1);
}

static int w25_prog(uint32_t a, const uint8_t *b, uint16_t n)
{
    while (n) {
        uint16_t c = (uint16_t)(256u - (a & 0xFFu)), i;
        if (c > n) c = n;
        w25_wren(); w25_addr(0x02, a);
        for (i = 0; i < c; i++) w25_x(b[i]);
        w25_cs(1);
        if (!w25_ready()) return 0;
        a += c; b += c; n -= c;
    }
    return 1;
}

static int w25_erase(uint32_t a)
{
    w25_wren(); w25_addr(0x20, a); w25_cs(1);
    return w25_ready();
}

/* --- directory ---------------------------------------------------------- */
static int fs_is_dir(void)
{
    return fs_dir[0] == 'W' && fs_dir[1] == '2' && fs_dir[2] == '5' &&
           fs_dir[3] == 'F' && fs_dir[4] == 'S' && fs_dir[5] == '1';
}

static int fs_save(void) { return w25_erase(0) && w25_prog(0, fs_dir, FS_DIR_LEN); }

static int fs_read_dir(void)
{
    w25_read(0, fs_dir, FS_DIR_LEN);
    return 1;
}

static int fs_load(void) { return fs_read_dir() && fs_is_dir(); }

static int fs_is_blank(void)
{
    uint16_t i;
    for (i = 0; i < FS_DIR_LEN; i++) {
        if (fs_dir[i] != 0xFFu) return 0;
    }
    return 1;
}

static int fs_new(void)
{
    static const uint8_t magic[8] = {'W','2','5','F','S','1',0,0};
    return w25_erase(0) && w25_prog(0, magic, 8);
}

static uint16_t fs_size_e(uint8_t *e)
{
    return (uint16_t)(((uint16_t)e[24] << 8) | e[25]);
}

static int fs_find(const char *nm, uint16_t nl, uint8_t *idx)
{
    uint8_t i;
    uint16_t j;
    if (nl == 0u || nl > 23u) return 0;
    for (i = 0; i < FS_FILES; i++) {
        uint8_t *e = fs_ent(i);
        if (e[26] != 1u) continue;
        for (j = 0; j < nl && e[j] == (uint8_t)nm[j]; j++) {}
        if (j == nl && e[nl] == 0u) { *idx = i; return 1; }
    }
    return 0;
}

static int w25_hw_init(void)
{
    uint32_t id;

    if (!mp_hal_spi_init(FS_SPI_ID, 1000000UL, 0, FS_SCK, FS_MOSI, FS_MISO))
        return 0;
    fs_cs = FS_CS;
    mp_hal_gpio_init(FS_CS, MP_PIN_OUT, MP_PIN_PULL_NONE, 1);
    mp_hal_gpio_write(FS_CS, 1);
    /* Accept Winbond W25Q series (0xEF, memory type 0x40) with enough
     * capacity for the flat layout (directory + 16 x 64 KiB slots). */
    id = w25_id();
    /* The 1 MiB slots plus directory require at least a W25Q16. */
    return (id >= 0xEF4015UL && id <= 0xEF401FUL);
}

static int fs_mount_do(void)
{
    fs_up = 0;
    if (!w25_hw_init()) return 0;
    if (!fs_read_dir()) return 0;
    if (!fs_is_dir()) {
        /* Only a fully erased (all 0xFF) directory is auto-formatted. */
        if (!fs_is_blank() || !fs_new()) { fs_up = 0; return 0; }
    }
    fs_up = 1;
    return 1;
}

static int fs_ready(void)
{
    if (!fs_up || !fs_load()) { mp_error_set("fs not mounted"); return 0; }
    return 1;
}

static MpValue fs_mount_fn(const MpCall *c)
{
    (void)c;
    return fs_mount_do() ? mp_bool(1) : fs_err("W25Qxx not found");
}

static MpValue fs_list_fn(const MpCall *c)
{
    MpValue r;
    uint8_t i;
    (void)c;
    if (!fs_ready()) return mp_none();
    r = mp_list_new(4u);
    if (r.type != MP_LIST) return fs_err(msg_out_of_memory);
    for (i = 0; i < FS_FILES; i++) {
        uint8_t *e = fs_ent(i);
        if (e[26] == 1u) {
            uint16_t n = 0;
            MpValue sv;
            while (n < 23u && e[n]) n++;
            sv = mp_str_new((const char *)e, n);
            if (sv.type != MP_STR || mp_list_append(r, sv) != 0) {
                mp_release(sv); mp_release(r); return mp_none();
            }
            mp_release(sv);
        }
    }
    return r;
}

static MpValue fs_read_idx(uint8_t idx)
{
    uint16_t sz = fs_size_e(fs_ent(idx));
    MpValue r;
    MpStr *s;

    r = mp_str_alloc(sz);
    if (r.type != MP_STR || !r.u.p) return fs_err(msg_out_of_memory);
    s = (MpStr *)r.u.p;
    if (sz) w25_read(FS_SEC + (uint32_t)idx * FS_SPAN * FS_SEC,
                     (uint8_t *)s->buf, sz);
    return r;
}

static MpValue fs_read_fn(const MpCall *c)
{
    const char *nm; uint16_t nl; uint8_t idx;
    if (c->nargs < 1 || !fs_name(c->args[0], &nm, &nl)) return fs_err("expected filename");
    if (!fs_ready()) return mp_none();
    if (!fs_find(nm, nl, &idx)) return fs_err("file not found");
    return fs_read_idx(idx);
}

static MpValue fs_write_fn(const MpCall *c)
{
    const char *nm, *dp; uint16_t nl, dl, i, k;
    uint8_t idx = 0xFF, need, *e;

    if (c->nargs < 2 || !fs_name(c->args[0], &nm, &nl) ||
        !fs_name(c->args[1], &dp, &dl))
        return fs_err("expected filename and text");
    if (nl == 0u || nl > 23u) return fs_err("invalid filename");
    for (i = 0; i < nl; i++) if (nm[i] == 0) return fs_err("invalid filename");
    if (!fs_ready()) return mp_none();

    if (!fs_find(nm, nl, &idx)) {
        for (k = 0; k < FS_FILES; k++) {
            if (fs_ent((uint8_t)k)[26] != 1u) { idx = (uint8_t)k; break; }
        }
        if (idx == 0xFF) return fs_err("too many files");
    }
#if MP_ENABLE_VFS
    if (mp_vfs_busy(idx)) return fs_err("file is open");
#endif
    need = (uint8_t)(((uint32_t)dl + 4095UL) / 4096UL);
    for (k = 0; k < need; k++) {
        if (!w25_erase(FS_SEC + (uint32_t)idx * FS_SPAN * FS_SEC + (uint32_t)k * FS_SEC))
            return fs_err("erase failed");
    }
    if (dl && !w25_prog(FS_SEC + (uint32_t)idx * FS_SPAN * FS_SEC,
                        (const uint8_t *)dp, dl))
        return fs_err("write failed");

    e = fs_ent(idx);
    for (i = 0; i < 32u; i++) e[i] = 0;
    for (i = 0; i < nl; i++) e[i] = (uint8_t)nm[i];
    e[24] = (uint8_t)(dl >> 8); e[25] = (uint8_t)dl; e[26] = 1u;
    return fs_save() ? mp_none() : fs_err("directory write failed");
}

static MpValue fs_remove_fn(const MpCall *c)
{
    const char *nm; uint16_t nl, i; uint8_t idx, *e;
    if (c->nargs < 1 || !fs_name(c->args[0], &nm, &nl)) return fs_err("expected filename");
    if (!fs_ready()) return mp_none();
    if (!fs_find(nm, nl, &idx)) return fs_err("file not found");
#if MP_ENABLE_VFS
    if (mp_vfs_busy(idx)) return fs_err("file is open");
#endif
    e = fs_ent(idx);
    for (i = 0; i < 27u; i++) e[i] = 0;
    return fs_save() ? mp_none() : fs_err("directory write failed");
}

#if MP_ENABLE_VFS
int mp_store_ready(void)
{
    uint8_t i;
    uint16_t j;

    if (!fs_up) {
        if (!w25_hw_init()) return FS_VFS_EIO;
    }
    /* Re-read and verify only; never format unknown media here. */
    if (!fs_read_dir() || !fs_is_dir()) return FS_VFS_EIO;
    for (i = 0; i < FS_FILES; i++) {
        uint8_t *e = fs_ent(i);
        if (e[26] != 1u) {
            if (e[26] != 0u && e[26] != 0xFFu) return FS_VFS_EIO;
            continue;
        }
        if (e[0] == 0u) return FS_VFS_EIO;
        for (j = 0; j < 24u && e[j] != 0; j++) {}
        if (j == 24u) return FS_VFS_EIO;
    }
    fs_up = 1;
    return 0;
}

int mp_store_entry(uint8_t slot, char *name, uint16_t *size)
{
    uint8_t *e;
    uint16_t i;

    if (slot >= FS_FILES || name == 0 || size == 0) return FS_VFS_EINVAL;
    e = fs_ent(slot);
    if (e[26] != 1u) {
        for (i = 0; i < 24u; i++) name[i] = 0;
        return FS_VFS_ENOENT;
    }
    fs_vget_name(e, name);
    *size = fs_size_e(e);
    return 0;
}

void mp_store_space(uint16_t *blocks, uint16_t *free_blocks,
                    uint16_t *free_slots)
{
    uint8_t i;
    uint16_t used = 0, frees = 0;
    const uint16_t total = (uint16_t)(FS_FILES * FS_SPAN);

    for (i = 0; i < FS_FILES; i++) {
        uint8_t *e = fs_ent(i);
        if (e[26] == 1u) {
            uint16_t sz = fs_size_e(e);
            used = (uint16_t)(used +
                   (uint16_t)(((uint32_t)sz + FS_SEC - 1u) / FS_SEC));
        } else {
            frees++;
        }
    }
    if (used > total) used = total;
    if (blocks != 0) *blocks = total;
    if (free_blocks != 0) *free_blocks = (uint16_t)(total - used);
    if (free_slots != 0) *free_slots = frees;
}

int mp_store_read(uint8_t slot, uint16_t pos, uint8_t *buf, uint16_t len)
{
    uint8_t *e;
    uint16_t sz;

    if (slot >= FS_FILES) return FS_VFS_EINVAL;
    e = fs_ent(slot);
    if (e[26] != 1u) return FS_VFS_ENOENT;
    sz = fs_size_e(e);
    if (len == 0u) return 0;
    if (buf == 0 || (uint32_t)pos + (uint32_t)len > (uint32_t)sz)
        return FS_VFS_EINVAL;
    w25_read(FS_SEC + (uint32_t)slot * FS_SPAN * FS_SEC + pos, buf, len);
    return 0;
}

#ifndef MP_FS_PROBE
int mp_store_create(const char *name, uint8_t *slot)
{
    uint16_t nl, i;
    uint8_t k, *e;

    if (slot == 0 || !fs_vname(name, &nl)) return FS_VFS_EINVAL;
    if (fs_find(name, nl, &k)) return FS_VFS_EEXIST;
    for (k = 0; k < FS_FILES; k++) {
        if (fs_ent(k)[26] != 1u) break;
    }
    if (k == FS_FILES) return FS_VFS_ENOSPC;
    e = fs_ent(k);
    for (i = 0; i < 32u; i++) e[i] = 0;
    fs_vset_name(e, name, nl);
    e[26] = 1u;
    *slot = k;
    return 0;
}

int mp_store_remove(uint8_t slot)
{
    uint8_t *e;
    uint16_t i;

    if (slot >= FS_FILES) return FS_VFS_EINVAL;
    e = fs_ent(slot);
    if (e[26] != 1u) return FS_VFS_ENOENT;
    for (i = 0; i < 27u; i++) e[i] = 0;
    return 0;
}

int mp_store_rename(uint8_t slot, const char *name)
{
    uint16_t nl, i;
    uint8_t k, *e;

    if (slot >= FS_FILES) return FS_VFS_EINVAL;
    e = fs_ent(slot);
    if (e[26] != 1u) return FS_VFS_ENOENT;
    if (!fs_vname(name, &nl)) return FS_VFS_EINVAL;
    for (k = 0; k < FS_FILES; k++) {
        uint8_t *o;
        if (k == slot) continue;
        o = fs_ent(k);
        if (o[26] != 1u) continue;
        for (i = 0; i < nl && o[i] == (uint8_t)name[i]; i++) {}
        if (i == nl && o[nl] == 0u) return FS_VFS_EEXIST;
    }
    fs_vset_name(e, name, nl);
    return 0;
}

/* Update sectors in [from, to): preserve bytes below old_size, overlay
 * [pos, end) when buf != NULL, and zero gap/tail bytes. */
static int w25_update(uint8_t slot, uint16_t old_size, uint16_t from,
                      uint16_t to, uint16_t pos, const uint8_t *buf,
                      uint16_t end, uint8_t *tmp)
{
    uint16_t first, last, s, i;
    uint32_t base, phys, offs, off;
    uint8_t full_write, need_read;

    base = FS_SEC + (uint32_t)slot * FS_SPAN * FS_SEC;
    first = (uint16_t)(from / FS_SEC);
    last = (uint16_t)(((uint32_t)to - 1u) / FS_SEC);
    for (s = first; s <= last; s++) {
        offs = (uint32_t)s * FS_SEC;
        phys = base + offs;
        full_write = (uint8_t)(buf != 0 && (uint32_t)pos <= offs &&
                               (uint32_t)end >= offs + FS_SEC);
        need_read = (uint8_t)((uint32_t)old_size > offs && !full_write);
        if (need_read) w25_read(phys, tmp, (uint16_t)FS_SEC);
        for (i = 0; i < FS_SEC; i++) {
            off = offs + (uint32_t)i;
            if (buf != 0 && off >= (uint32_t)pos && off < (uint32_t)end)
                tmp[i] = buf[(uint16_t)(off - (uint32_t)pos)];
            else if (off >= (uint32_t)old_size)
                tmp[i] = 0;
        }
        if (!w25_erase(phys) || !w25_prog(phys, tmp, (uint16_t)FS_SEC))
            return FS_VFS_EIO;
    }
    return 0;
}

int mp_store_resize(uint8_t slot, uint16_t size)
{
    uint8_t *e;
    uint16_t oldsz;
    uint8_t *tmp;
    int rc;

    if (slot >= FS_FILES) return FS_VFS_EINVAL;
    e = fs_ent(slot);
    if (e[26] != 1u) return FS_VFS_ENOENT;
    oldsz = fs_size_e(e);
    if (size == oldsz) return 0;
    if (size < oldsz) {
        e[24] = (uint8_t)(size >> 8); e[25] = (uint8_t)size;
        return 0;
    }
    tmp = (uint8_t *)mp_alloc(4096u);
    if (tmp == 0) return FS_VFS_ENOMEM;
    rc = w25_update(slot, oldsz, oldsz, size, 0, 0, 0, tmp);
    mp_free(tmp);
    if (rc != 0) return rc;
    e[24] = (uint8_t)(size >> 8); e[25] = (uint8_t)size;
    return 0;
}

int mp_store_write(uint8_t slot, uint16_t pos, const uint8_t *buf,
                   uint16_t len)
{
    uint8_t *e;
    uint16_t oldsz, newsz, from;
    uint32_t end;
    uint8_t *tmp;
    int rc;

    if (slot >= FS_FILES) return FS_VFS_EINVAL;
    e = fs_ent(slot);
    if (e[26] != 1u) return FS_VFS_ENOENT;
    if (len == 0u) return 0;
    if (buf == 0) return FS_VFS_EINVAL;
    end = (uint32_t)pos + (uint32_t)len;
    if (end > 65535UL) return FS_VFS_EFBIG;
    oldsz = fs_size_e(e);
    newsz = (uint16_t)end;
    if (oldsz > newsz) newsz = oldsz;
    from = pos < oldsz ? pos : oldsz;
    tmp = (uint8_t *)mp_alloc(4096u);
    if (tmp == 0) return FS_VFS_ENOMEM;
    rc = w25_update(slot, oldsz, from, (uint16_t)end, pos, buf,
                    (uint16_t)end, tmp);
    mp_free(tmp);
    if (rc != 0) return rc;
    e[24] = (uint8_t)(newsz >> 8);
    e[25] = (uint8_t)newsz;
    return 0;
}

int mp_store_commit(void)
{
    if (!fs_up) return FS_VFS_EIO;
    return fs_save() ? 0 : FS_VFS_EIO;
}
#endif /* MP_FS_PROBE */
#endif /* MP_ENABLE_VFS */

void mp_fs_boot(void)
{
    uint8_t idx;
    uint16_t i = 0;
    MpValue r;

    mp_error_clear();
    if (!fs_mount_do()) return;
    if (!fs_load() || !fs_find("main.py", 7u, &idx)) return;
    r = fs_read_idx(idx);
    if (r.type != MP_STR || !r.u.p) {
        mp_error_clear();
        return;
    }
    if (mp_exec_source(((const MpStr *)r.u.p)->buf) != 0) {
        mp_hal_write("\r\nmain.py: ", 11);
        while (mp_error_msg[i] && i < 95u) i++;
        mp_hal_write(mp_error_msg, i);
        mp_hal_write("\r\n", 2);
        mp_error_clear();
    }
    mp_release(r);
}

#elif (MP_FS_BACKEND == MP_FS_INTERNAL)

/*
 * Internal EEPROM/flash filesystem.
 *
 * Layout (addresses are offsets from EEPROM address 0 = flash FC:2800):
 *   sector 0 (512 bytes): directory
 *     8-byte magic "MPFS2\0\0\0" + 16 x 28-byte entries
 *     entry: name[24], size_hi, size_lo, start_sector, sector_count
 *   sector 1 .. MP_INTERNAL_FLASH_SECTORS-1: file data, contiguous sectors
 *     (512 bytes each); files are dynamically allocated and freed on remove.
 */
#define FS_DIR_LEN     (8u + FS_FILES * 28u)   /* 456 bytes */
#define FS_SIZE_MAX    ((uint32_t)(MP_INTERNAL_FLASH_SECTORS - 1) * MP_NVM_SECTOR_SIZE)

static uint8_t fs_up;
static uint8_t fs_dir[FS_DIR_LEN];

static uint8_t *fs_ent(uint8_t i) { return &fs_dir[8u + (uint16_t)i * 28u]; }

static int fs_is_dir(void)
{
    return fs_dir[0] == 'M' && fs_dir[1] == 'P' && fs_dir[2] == 'F' &&
           fs_dir[3] == 'S' && fs_dir[4] == '2';
}

static int fs_read_dir(void)
{
    return mp_hal_nvm_read(0, fs_dir, FS_DIR_LEN);
}

static int fs_load(void)
{
    return fs_read_dir() && fs_is_dir();
}

static int fs_is_blank(void)
{
    uint16_t i;
    for (i = 0; i < FS_DIR_LEN; i++) {
        if (fs_dir[i] != 0xFFu) return 0;
    }
    return 1;
}

#ifndef MP_FS_PROBE
static int fs_save(void)
{
    return mp_hal_nvm_erase_sector(0) &&
           mp_hal_nvm_write(0, fs_dir, FS_DIR_LEN);
}

static int fs_new(void)
{
    uint16_t i;
    for (i = 0; i < FS_DIR_LEN; i++) fs_dir[i] = 0;
    fs_dir[0] = 'M'; fs_dir[1] = 'P'; fs_dir[2] = 'F';
    fs_dir[3] = 'S'; fs_dir[4] = '2';
    /* All bytes being programmed were just verified erased. Preserve the
     * unused tail of sector 0 and avoid an extra erase on first mount. */
    return mp_hal_nvm_write(0, fs_dir, FS_DIR_LEN);
}
#endif

static uint16_t fs_size_e(uint8_t *e)
{
    return (uint16_t)(((uint16_t)e[24] << 8) | e[25]);
}

static int fs_find(const char *nm, uint16_t nl, uint8_t *idx)
{
    uint8_t i;
    uint16_t j;
    if (nl == 0u || nl > 23u) return 0;
    for (i = 0; i < FS_FILES; i++) {
        uint8_t *e = fs_ent(i);
        if (e[0] == 0u) continue;
        for (j = 0; j < nl && e[j] == (uint8_t)nm[j]; j++) {}
        if (j == nl && e[nl] == 0u) { *idx = i; return 1; }
    }
    return 0;
}

static int ivfs_verify_dir(void)
{
    uint8_t i, k, *e, *o;
    uint16_t j, s, n, sz;

    if (!fs_is_dir()) return 0;
    for (i = 0; i < FS_FILES; i++) {
        e = fs_ent(i);
        if (e[0] == 0u) continue;
        for (j = 0; j < 24u && e[j] != 0; j++) {}
        if (j == 24u) return 0;
        s = e[26];
        n = e[27];
        if ((s == 0u) != (n == 0u)) return 0;
        if ((uint32_t)s + (uint32_t)n > (uint32_t)MP_INTERNAL_FLASH_SECTORS)
            return 0;
        sz = fs_size_e(e);
        if ((uint32_t)sz > (uint32_t)n * MP_NVM_SECTOR_SIZE) return 0;
        if (n == 0u) continue;
        for (k = 0; k < i; k++) {
            o = fs_ent(k);
            if (o[0] == 0u || o[27] == 0u) continue;
            if (s < (uint16_t)((uint16_t)o[26] + o[27]) &&
                o[26] < (uint16_t)(s + n)) return 0;
        }
    }
    return 1;
}

/* Return NULL on success. Keep boot silent and report the failed stage on
 * explicit mount. The probe build never creates a directory, even on blank media. */
static const char *fs_mount_error(void)
{
    fs_up = 0;
    if (!mp_hal_nvm_init()) return "IAP init failed";
    if (!fs_read_dir()) return "IAP directory read failed";
    if (!fs_is_dir()) {
        if (!fs_is_blank()) return "unknown EEPROM directory";
#ifdef MP_FS_PROBE
        return "blank EEPROM directory";
#else
        if (!fs_new()) return "directory init failed";
#endif
    }
    if (!ivfs_verify_dir()) return "invalid directory entry";
    fs_up = 1;
    return NULL;
}

static int fs_ready(void)
{
    if (!fs_up || !fs_load()) { mp_error_set("fs not mounted"); return 0; }
    return 1;
}

#ifndef MP_FS_PROBE
static int fs_sector_busy(uint16_t sec, uint8_t ignore)
{
    uint8_t i;
    for (i = 0; i < FS_FILES; i++) {
        uint8_t *e = fs_ent(i);
        uint16_t s, n;
        if (i == ignore || e[0] == 0u) continue;
        s = e[26];
        n = e[27];
        if (n != 0u && sec >= s && sec < (uint16_t)(s + n)) return 1;
    }
    return 0;
}

static int fs_alloc(uint16_t need, uint8_t ignore, uint8_t *start_out)
{
    uint16_t s;
    uint16_t run = 0;

    if (need == 0u) { *start_out = 0; return 1; }
    for (s = 1; s < MP_INTERNAL_FLASH_SECTORS; s++) {
        if (!fs_sector_busy(s, ignore)) {
            run++;
            if (run == need) {
                *start_out = (uint8_t)(s + 1u - need);
                return 1;
            }
        } else {
            run = 0;
        }
    }
    return 0;
}

#endif

static MpValue fs_mount_fn(const MpCall *c)
{
    const char *err;
    (void)c;
    err = fs_mount_error();
    return err ? fs_err(err) : mp_bool(1);
}

static MpValue fs_list_fn(const MpCall *c)
{
    MpValue r;
    uint8_t i;
    (void)c;
    if (!fs_ready()) return mp_none();
    r = mp_list_new(4u);
    if (r.type != MP_LIST) return fs_err(msg_out_of_memory);
    for (i = 0; i < FS_FILES; i++) {
        uint8_t *e = fs_ent(i);
        if (e[0] != 0u) {
            uint16_t n = 0;
            MpValue sv;
            while (n < 23u && e[n]) n++;
            sv = mp_str_new((const char *)e, n);
            if (sv.type != MP_STR || mp_list_append(r, sv) != 0) {
                mp_release(sv); mp_release(r); return mp_none();
            }
            mp_release(sv);
        }
    }
    return r;
}

static MpValue fs_read_idx(uint8_t idx)
{
    uint8_t *e = fs_ent(idx);
    uint16_t sz = fs_size_e(e);
    uint32_t cap = (uint32_t)e[27] * MP_NVM_SECTOR_SIZE;
    MpValue r;
    MpStr *s;

    if ((uint32_t)sz > cap) return fs_err("corrupt file");
    r = mp_str_alloc(sz);
    if (r.type != MP_STR || !r.u.p) return fs_err(msg_out_of_memory);
    s = (MpStr *)r.u.p;
    if (sz && !mp_hal_nvm_read((uint32_t)e[26] * MP_NVM_SECTOR_SIZE,
                               (uint8_t *)s->buf, sz)) {
        mp_release(r);
        return fs_err("read failed");
    }
    return r;
}

static MpValue fs_read_fn(const MpCall *c)
{
    const char *nm; uint16_t nl; uint8_t idx;
    if (c->nargs < 1 || !fs_name(c->args[0], &nm, &nl)) return fs_err("expected filename");
    if (!fs_ready()) return mp_none();
    if (!fs_find(nm, nl, &idx)) return fs_err("file not found");
    return fs_read_idx(idx);
}

#ifdef MP_FS_PROBE
/* No implicit mount or main.py execution. Only report classification, never
 * file contents. Check the end of the configured area independently of sector 0. */
void mp_fs_boot(void) {}

static MpValue fs_probe_fn(const MpCall *c)
{
    const char *err;
    (void)c;
    err = fs_mount_error();
    return mp_str_cstr(err ? err : "MPFS2 OK");
}

static MpValue fs_probe_end_fn(const MpCall *c)
{
    uint8_t last;
    (void)c;
    return mp_bool(mp_hal_nvm_init() && mp_hal_nvm_read(
        (uint32_t)MP_INTERNAL_FLASH_SECTORS * MP_NVM_SECTOR_SIZE - 1u, &last, 1u));
}

static MpValue fs_write_fn(const MpCall *c)
{
    (void)c;
    return fs_err("read-only probe");
}
#define fs_remove_fn fs_write_fn
#else
static MpValue fs_write_fn(const MpCall *c)
{
    const char *nm, *dp; uint16_t nl, dl, i, k, need;
    uint8_t idx = 0xFF, dest = 0xFF, start = 0, *e;

    if (c->nargs < 2 || !fs_name(c->args[0], &nm, &nl) ||
        !fs_name(c->args[1], &dp, &dl))
        return fs_err("expected filename and text");
    if (nl == 0u || nl > 23u) return fs_err("invalid filename");
    for (i = 0; i < nl; i++) if (nm[i] == 0) return fs_err("invalid filename");
    if ((uint32_t)dl > FS_SIZE_MAX) return fs_err("file too large");
    if (!fs_ready()) return mp_none();

    if (!fs_find(nm, nl, &idx)) idx = 0xFF;
    if (idx != 0xFF) {
        dest = idx;
    } else {
        for (k = 0; k < FS_FILES; k++) {
            if (fs_ent((uint8_t)k)[0] == 0u) { dest = (uint8_t)k; break; }
        }
        if (dest == 0xFF) return fs_err("too many files");
    }
#if MP_ENABLE_VFS
    if (mp_vfs_busy(dest)) return fs_err("file is open");
#endif
    need = (uint16_t)(((uint32_t)dl + MP_NVM_SECTOR_SIZE - 1u) / MP_NVM_SECTOR_SIZE);
    if (need > 255u || !fs_alloc(need, idx, &start))
        return fs_err("no space");

    for (k = 0; k < need; k++) {
        if (!mp_hal_nvm_erase_sector(((uint32_t)start + k) * MP_NVM_SECTOR_SIZE))
            return fs_err("erase failed");
    }
    for (k = 0; k < need; k++) {
        uint16_t off = (uint16_t)(k * MP_NVM_SECTOR_SIZE);
        uint16_t chunk = dl - off;
        if (chunk > MP_NVM_SECTOR_SIZE) chunk = MP_NVM_SECTOR_SIZE;
        if (chunk && !mp_hal_nvm_write(((uint32_t)start + k) * MP_NVM_SECTOR_SIZE,
                                       (const uint8_t *)dp + off, chunk))
            return fs_err("write failed");
    }

    e = fs_ent(dest);
    for (i = 0; i < 28u; i++) e[i] = 0;
    for (i = 0; i < nl; i++) e[i] = (uint8_t)nm[i];
    e[24] = (uint8_t)(dl >> 8); e[25] = (uint8_t)dl;
    e[26] = start; e[27] = (uint8_t)need;
    return fs_save() ? mp_none() : fs_err("directory write failed");
}

static MpValue fs_remove_fn(const MpCall *c)
{
    const char *nm; uint16_t nl, i; uint8_t idx, *e;
    if (c->nargs < 1 || !fs_name(c->args[0], &nm, &nl)) return fs_err("expected filename");
    if (!fs_ready()) return mp_none();
    if (!fs_find(nm, nl, &idx)) return fs_err("file not found");
#if MP_ENABLE_VFS
    if (mp_vfs_busy(idx)) return fs_err("file is open");
#endif
    e = fs_ent(idx);
    for (i = 0; i < 28u; i++) e[i] = 0;
    return fs_save() ? mp_none() : fs_err("directory write failed");
}

void mp_fs_boot(void)
{
    uint8_t idx;
    uint16_t i = 0;
    MpValue r;

    mp_error_clear();
    if (fs_mount_error()) return;
    if (!fs_load() || !fs_find("main.py", 7u, &idx)) return;
    r = fs_read_idx(idx);
    if (r.type != MP_STR || !r.u.p) {
        mp_error_clear();
        return;
    }
    if (mp_exec_source(((const MpStr *)r.u.p)->buf) != 0) {
        mp_hal_write("\r\nmain.py: ", 11);
        while (mp_error_msg[i] && i < 95u) i++;
        mp_hal_write(mp_error_msg, i);
        mp_hal_write("\r\n", 2);
        mp_error_clear();
    }
    mp_release(r);
}

#endif /* MP_FS_PROBE */

#if MP_ENABLE_VFS
int mp_store_ready(void)
{
    if (!fs_up) {
        if (!mp_hal_nvm_init()) return FS_VFS_EIO;
    }
    if (!fs_read_dir() || !ivfs_verify_dir()) { fs_up = 0; return FS_VFS_EIO; }
    fs_up = 1;
    return 0;
}

int mp_store_entry(uint8_t slot, char *name, uint16_t *size)
{
    uint8_t *e;
    uint16_t i;

    if (slot >= FS_FILES || name == 0 || size == 0) return FS_VFS_EINVAL;
    e = fs_ent(slot);
    if (e[0] == 0u) {
        for (i = 0; i < 24u; i++) name[i] = 0;
        return FS_VFS_ENOENT;
    }
    fs_vget_name(e, name);
    *size = fs_size_e(e);
    return 0;
}

void mp_store_space(uint16_t *blocks, uint16_t *free_blocks,
                    uint16_t *free_slots)
{
    uint8_t i;
    uint16_t total = (uint16_t)(MP_INTERNAL_FLASH_SECTORS - 1u);
    uint16_t used = 0, frees = 0;

    for (i = 0; i < FS_FILES; i++) {
        uint8_t *e = fs_ent(i);
        if (e[0] != 0u)
            used = (uint16_t)(used + e[27]);
        else
            frees++;
    }
    if (used > total) used = total;
    if (blocks != 0) *blocks = total;
    if (free_blocks != 0) *free_blocks = (uint16_t)(total - used);
    if (free_slots != 0) *free_slots = frees;
}

int mp_store_read(uint8_t slot, uint16_t pos, uint8_t *buf, uint16_t len)
{
    uint8_t *e;
    uint16_t sz;

    if (slot >= FS_FILES) return FS_VFS_EINVAL;
    e = fs_ent(slot);
    if (e[0] == 0u) return FS_VFS_ENOENT;
    sz = fs_size_e(e);
    if (len == 0u) return 0;
    if (buf == 0 || (uint32_t)pos + (uint32_t)len > (uint32_t)sz)
        return FS_VFS_EINVAL;
    if ((uint32_t)pos + (uint32_t)len > (uint32_t)e[27] * MP_NVM_SECTOR_SIZE)
        return FS_VFS_EIO;
    if (!mp_hal_nvm_read((uint32_t)e[26] * MP_NVM_SECTOR_SIZE + pos,
                         buf, len))
        return FS_VFS_EIO;
    return 0;
}

#ifndef MP_FS_PROBE
static int ivfs_range_free(uint16_t start, uint16_t count, uint8_t ignore)
{
    uint16_t s;

    if (count == 0u) return 1;
    if ((uint32_t)start + (uint32_t)count > (uint32_t)MP_INTERNAL_FLASH_SECTORS)
        return 0;
    for (s = start; s < (uint16_t)(start + count); s++) {
        if (fs_sector_busy(s, ignore)) return 0;
    }
    return 1;
}

/* Ensure enough contiguous sectors for newsize. May relocate existing data
 * one sector at a time; the directory entry is updated by the caller on success. */
static int ivfs_alloc_for(uint8_t slot, uint8_t *e, uint16_t newsize,
                          uint8_t *tmp, uint8_t *start_out,
                          uint8_t *count_out)
{
    uint8_t old_start = e[26];
    uint8_t old_count = e[27];
    uint8_t new_start = 0;
    uint16_t need, k, sec;
    uint32_t addr;

    need = (uint16_t)(((uint32_t)newsize + MP_NVM_SECTOR_SIZE - 1u) /
                      MP_NVM_SECTOR_SIZE);
    if (need <= (uint16_t)old_count) {
        *start_out = old_start;
        *count_out = old_count;
        return 0;
    }
    if (old_count != 0u) {
        if (ivfs_range_free((uint16_t)old_start + (uint16_t)old_count,
                            (uint16_t)(need - (uint16_t)old_count), slot)) {
            *start_out = old_start;
            *count_out = (uint8_t)need;
            return 0;
        }
    }
    if (!fs_alloc(need, slot, &new_start)) return FS_VFS_ENOSPC;
    /* Copy in memmove order, including overlapping extents. */
    for (k = 0; k < old_count; k++) {
        sec = new_start < old_start ? k : (uint16_t)(old_count - 1u - k);
        addr = ((uint32_t)old_start + sec) * MP_NVM_SECTOR_SIZE;
        if (!mp_hal_nvm_read(addr, tmp, MP_NVM_SECTOR_SIZE)) return FS_VFS_EIO;
        addr = ((uint32_t)new_start + sec) * MP_NVM_SECTOR_SIZE;
        if (!mp_hal_nvm_erase_sector(addr) ||
            !mp_hal_nvm_write(addr, tmp, MP_NVM_SECTOR_SIZE)) return FS_VFS_EIO;
    }
    *start_out = new_start;
    *count_out = (uint8_t)need;
    return 0;
}

/* Update sectors in [from, to): preserve bytes below old_size, overlay
 * [pos, end) when buf != NULL, and zero gap/tail bytes. */
static int ivfs_update(uint8_t start, uint16_t old_size, uint16_t from,
                       uint16_t to, uint16_t pos, const uint8_t *buf,
                       uint16_t end, uint8_t *tmp)
{
    uint16_t first, last, sec, i;
    uint32_t phys, offs, off;
    uint8_t full_write, need_read;

    first = (uint16_t)(from / MP_NVM_SECTOR_SIZE);
    last = (uint16_t)(((uint32_t)to - 1u) / MP_NVM_SECTOR_SIZE);
    for (sec = first; sec <= last; sec++) {
        offs = (uint32_t)sec * MP_NVM_SECTOR_SIZE;
        phys = ((uint32_t)start + (uint32_t)sec) * MP_NVM_SECTOR_SIZE;
        full_write = (uint8_t)(buf != 0 && (uint32_t)pos <= offs &&
                               (uint32_t)end >= offs + MP_NVM_SECTOR_SIZE);
        need_read = (uint8_t)(offs < (uint32_t)old_size && !full_write);
        if (need_read && !mp_hal_nvm_read(phys, tmp, MP_NVM_SECTOR_SIZE))
            return FS_VFS_EIO;
        for (i = 0; i < MP_NVM_SECTOR_SIZE; i++) {
            off = offs + (uint32_t)i;
            if (buf != 0 && off >= (uint32_t)pos && off < (uint32_t)end)
                tmp[i] = buf[(uint16_t)(off - (uint32_t)pos)];
            else if (off >= (uint32_t)old_size)
                tmp[i] = 0;
        }
        if (!mp_hal_nvm_erase_sector(phys)) return FS_VFS_EIO;
        if (!mp_hal_nvm_write(phys, tmp, MP_NVM_SECTOR_SIZE))
            return FS_VFS_EIO;
    }
    return 0;
}

int mp_store_create(const char *name, uint8_t *slot)
{
    uint16_t nl, i;
    uint8_t k, *e;

    if (slot == 0 || !fs_vname(name, &nl)) return FS_VFS_EINVAL;
    if (fs_find(name, nl, &k)) return FS_VFS_EEXIST;
    for (k = 0; k < FS_FILES; k++) {
        if (fs_ent(k)[0] == 0u) break;
    }
    if (k == FS_FILES) return FS_VFS_ENOSPC;
    e = fs_ent(k);
    for (i = 0; i < 28u; i++) e[i] = 0;
    fs_vset_name(e, name, nl);
    *slot = k;
    return 0;
}

int mp_store_remove(uint8_t slot)
{
    uint8_t *e;
    uint16_t i;

    if (slot >= FS_FILES) return FS_VFS_EINVAL;
    e = fs_ent(slot);
    if (e[0] == 0u) return FS_VFS_ENOENT;
    for (i = 0; i < 28u; i++) e[i] = 0;
    return 0;
}

int mp_store_rename(uint8_t slot, const char *name)
{
    uint16_t nl, i;
    uint8_t k, *e, *o;

    if (slot >= FS_FILES) return FS_VFS_EINVAL;
    e = fs_ent(slot);
    if (e[0] == 0u) return FS_VFS_ENOENT;
    if (!fs_vname(name, &nl)) return FS_VFS_EINVAL;
    for (k = 0; k < FS_FILES; k++) {
        if (k == slot) continue;
        o = fs_ent(k);
        if (o[0] == 0u) continue;
        for (i = 0; i < nl && o[i] == (uint8_t)name[i]; i++) {}
        if (i == nl && o[nl] == 0u) return FS_VFS_EEXIST;
    }
    fs_vset_name(e, name, nl);
    return 0;
}

int mp_store_resize(uint8_t slot, uint16_t size)
{
    uint8_t *e;
    uint16_t old_size, new_count;
    uint8_t start = 0, count = 0;
    uint8_t *tmp;
    int rc;

    if (slot >= FS_FILES) return FS_VFS_EINVAL;
    e = fs_ent(slot);
    if (e[0] == 0u) return FS_VFS_ENOENT;
    if ((uint32_t)size > FS_SIZE_MAX) return FS_VFS_EFBIG;
    old_size = fs_size_e(e);
    if (size == old_size) return 0;
    if (size < old_size) {
        new_count = (uint16_t)(((uint32_t)size + MP_NVM_SECTOR_SIZE - 1u) /
                               MP_NVM_SECTOR_SIZE);
        e[24] = (uint8_t)(size >> 8);
        e[25] = (uint8_t)size;
        if (new_count == 0u) {
            e[26] = 0; e[27] = 0;
        } else if (new_count < (uint16_t)e[27]) {
            e[27] = (uint8_t)new_count;
        }
        return 0;
    }
    tmp = (uint8_t *)mp_alloc(MP_NVM_SECTOR_SIZE);
    if (tmp == 0) return FS_VFS_ENOMEM;
    rc = ivfs_alloc_for(slot, e, size, tmp, &start, &count);
    if (rc == 0)
        rc = ivfs_update(start, old_size, old_size, size, 0, 0, 0, tmp);
    if (rc == 0) {
        e[26] = start;
        e[27] = count;
        e[24] = (uint8_t)(size >> 8);
        e[25] = (uint8_t)size;
    }
    mp_free(tmp);
    return rc;
}

int mp_store_write(uint8_t slot, uint16_t pos, const uint8_t *buf,
                   uint16_t len)
{
    uint8_t *e;
    uint32_t end32;
    uint16_t old_size, new_size, from;
    uint8_t start = 0, count = 0;
    uint8_t *tmp;
    int rc;

    if (slot >= FS_FILES) return FS_VFS_EINVAL;
    e = fs_ent(slot);
    if (e[0] == 0u) return FS_VFS_ENOENT;
    if (len == 0u) return 0;
    if (buf == 0) return FS_VFS_EINVAL;
    end32 = (uint32_t)pos + (uint32_t)len;
    if (end32 > (uint32_t)FS_SIZE_MAX || end32 > 65535UL)
        return FS_VFS_EFBIG;
    old_size = fs_size_e(e);
    new_size = (uint16_t)end32;
    if (old_size > new_size) new_size = old_size;
    from = pos < old_size ? pos : old_size;
    tmp = (uint8_t *)mp_alloc(MP_NVM_SECTOR_SIZE);
    if (tmp == 0) return FS_VFS_ENOMEM;
    rc = ivfs_alloc_for(slot, e, new_size, tmp, &start, &count);
    if (rc == 0)
        rc = ivfs_update(start, old_size, from, (uint16_t)end32, pos, buf,
                         (uint16_t)end32, tmp);
    if (rc == 0) {
        e[26] = start;
        e[27] = count;
        e[24] = (uint8_t)(new_size >> 8);
        e[25] = (uint8_t)new_size;
    }
    mp_free(tmp);
    return rc;
}

int mp_store_commit(void)
{
    if (!fs_up) return FS_VFS_EIO;
    return fs_save() ? 0 : FS_VFS_EIO;
}
#endif /* MP_FS_PROBE */
#endif /* MP_ENABLE_VFS */

#else /* MP_FS_NONE */

static MpValue fs_unavail(const MpCall *c)
{
    (void)c;
    return fs_err("filesystem disabled");
}

void mp_fs_boot(void) {}

#if MP_ENABLE_VFS
int mp_store_ready(void) { return FS_VFS_EIO; }
int mp_store_entry(uint8_t slot, char *name, uint16_t *size)
{
    (void)slot; (void)name; (void)size; return FS_VFS_ENOENT;
}
int mp_store_read(uint8_t slot, uint16_t pos, uint8_t *buf, uint16_t len)
{
    (void)slot; (void)pos; (void)buf; (void)len; return FS_VFS_EIO;
}
void mp_store_space(uint16_t *blocks, uint16_t *free_blocks,
                    uint16_t *free_slots)
{
    if (blocks != 0) *blocks = 0;
    if (free_blocks != 0) *free_blocks = 0;
    if (free_slots != 0) *free_slots = 0;
}
#endif

#endif /* MP_FS_BACKEND */

#if MP_ENABLE_VFS && (defined(MP_FS_PROBE) || (MP_FS_BACKEND == MP_FS_NONE))
#if defined(MP_FS_PROBE)
#define FS_VFS_RO_ERR FS_VFS_EROFS
#else
#define FS_VFS_RO_ERR FS_VFS_EIO
#endif
int mp_store_create(const char *name, uint8_t *slot)
{
    (void)name; (void)slot; return FS_VFS_RO_ERR;
}
int mp_store_resize(uint8_t slot, uint16_t size)
{
    (void)slot; (void)size; return FS_VFS_RO_ERR;
}
int mp_store_write(uint8_t slot, uint16_t pos, const uint8_t *buf,
                   uint16_t len)
{
    (void)slot; (void)pos; (void)buf; (void)len; return FS_VFS_RO_ERR;
}
int mp_store_commit(void) { return FS_VFS_RO_ERR; }
int mp_store_remove(uint8_t slot) { (void)slot; return FS_VFS_RO_ERR; }
int mp_store_rename(uint8_t slot, const char *name)
{
    (void)slot; (void)name; return FS_VFS_RO_ERR;
}
#endif

#if (MP_FS_BACKEND == MP_FS_W25Q64) || (MP_FS_BACKEND == MP_FS_INTERNAL)
#define FS_FN_MOUNT  fs_mount_fn
#define FS_FN_LIST   fs_list_fn
#define FS_FN_READ   fs_read_fn
#define FS_FN_WRITE  fs_write_fn
#define FS_FN_REMOVE fs_remove_fn
#else
#define FS_FN_MOUNT  fs_unavail
#define FS_FN_LIST   fs_unavail
#define FS_FN_READ   fs_unavail
#define FS_FN_WRITE  fs_unavail
#define FS_FN_REMOVE fs_unavail
#endif

static const MpModuleEnt fs_ents[] = {
#ifdef MP_FS_PROBE
    MP_ENT_NATIVE_("probe", fs_probe_fn),
    MP_ENT_NATIVE_("probe_end", fs_probe_end_fn),
#endif
    MP_ENT_NATIVE_("mount",  FS_FN_MOUNT),
    MP_ENT_NATIVE_("list",   FS_FN_LIST),
    MP_ENT_NATIVE_("read",   FS_FN_READ),
    MP_ENT_NATIVE_("write",  FS_FN_WRITE),
    MP_ENT_NATIVE_("remove", FS_FN_REMOVE),
};
const MpModule mp_module_fs =
    MP_STATIC_MODULE("fs", fs_ents, (uint16_t)(sizeof(fs_ents) / sizeof(fs_ents[0])), NULL);
