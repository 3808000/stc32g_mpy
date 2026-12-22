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

#define FS_FILES 16u

static MpValue fs_err(const char *m) { mp_error_set(m); return mp_none(); }

static int fs_name(MpValue v, const char **s, uint16_t *n)
{
    if (v.type != MP_STR || !v.u.p) return 0;
    *s = ((const MpStr *)v.u.p)->buf;
    *n = ((const MpStr *)v.u.p)->len;
    return 1;
}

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

static int fs_mount_do(void)
{
    uint32_t id;

    fs_up = 0;
    if (!mp_hal_spi_init(FS_SPI_ID, 1000000UL, 0, FS_SCK, FS_MOSI, FS_MISO))
        return 0;
    fs_cs = FS_CS;
    mp_hal_gpio_init(FS_CS, MP_PIN_OUT, MP_PIN_PULL_NONE, 1);
    mp_hal_gpio_write(FS_CS, 1);
    /* Accept Winbond W25Q series (0xEF, memory type 0x40) with enough
     * capacity for the flat layout (directory + 16 x 64 KiB slots).
     * Only a fully erased (all 0xFF) directory is auto-formatted. */
    id = w25_id();
    /* The 1 MiB slots plus directory require at least a W25Q16. */
    if (id < 0xEF4015UL || id > 0xEF401FUL) return 0;
    if (!fs_read_dir()) return 0;
    if (!fs_is_dir()) {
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
    e = fs_ent(idx);
    for (i = 0; i < 27u; i++) e[i] = 0;
    return fs_save() ? mp_none() : fs_err("directory write failed");
}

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
    return fs_save();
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

/* Return NULL on success. Keep boot silent and report the failed stage on
 * explicit mount. The probe build never creates a directory, even on blank media. */
static const char *fs_mount_error(void)
{
    uint8_t *e;
    uint16_t s;
    uint8_t i;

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
    for (i = 0; i < FS_FILES; i++) {
        e = fs_ent(i);
        if (e[0] == 0u) continue;
        s = e[26];
        if ((s == 0u) != (e[27] == 0u) || s + e[27] > MP_INTERNAL_FLASH_SECTORS)
            return "invalid directory entry";
    }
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
    uint8_t last;
    (void)c;
    err = fs_mount_error();
    if (err) return mp_str_cstr(err);
    return mp_str_cstr("MPFS2 OK");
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

#else /* MP_FS_NONE */

static MpValue fs_unavail(const MpCall *c)
{
    (void)c;
    return fs_err("filesystem disabled");
}

void mp_fs_boot(void) {}

#endif /* MP_FS_BACKEND */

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
    MP_ENT_NATIVE_("mount",  FS_FN_MOUNT),
    MP_ENT_NATIVE_("list",   FS_FN_LIST),
    MP_ENT_NATIVE_("read",   FS_FN_READ),
    MP_ENT_NATIVE_("write",  FS_FN_WRITE),
    MP_ENT_NATIVE_("remove", FS_FN_REMOVE),
};
const MpModule mp_module_fs =
    MP_STATIC_MODULE("fs", fs_ents, (uint16_t)(sizeof(fs_ents) / sizeof(fs_ents[0])), NULL);
