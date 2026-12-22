/*
 * Runtime memory: fixed 48KB object heap and 48KB AST arena.
 *
 * No malloc/free are used. Both host and target use this implementation.
 * Blocks are 8-byte aligned; the header is 8 bytes so payloads stay aligned.
 * All arithmetic on sizes uses explicit 32-bit types.
 */
#include "mpy.h"

/* C251 pointers are 4-byte generic and its stdint.h has no uintptr_t.  The
 * host build keeps the native pointer-sized type so 64-bit hosts still work. */
#if defined(__C251__)
typedef uint32_t mp_uintptr_t;
#define MP_MEMSPACE huge   /* 96KB heap+arena exceeds the 64KB xdata segment */
#else
typedef uintptr_t mp_uintptr_t;
#define MP_MEMSPACE
#endif

#define BLK_MAGIC 0x5A3Cu
#define BLK_USED  0x0001u

typedef struct HeapBlk {
    uint32_t size;    /* payload size in bytes, multiple of 8 */
    uint16_t flags;   /* BLK_USED */
    uint16_t magic;   /* BLK_MAGIC */
} HeapBlk;

/*
 * Unions force the array base to be suitably aligned for host pointers and
 * 32-bit words while still reserving exactly MP_HEAP_SIZE bytes of storage.
 * On SDCC mcs251 these static arrays are placed in XRAM by the large model.
 */
static union {
    void    *align_ptr;
    uint32_t align_u32;
    uint8_t  bytes[MP_HEAP_SIZE];
} MP_MEMSPACE heap_store;

static union {
    void    *align_ptr;
    uint32_t align_u32;
    uint8_t  bytes[MP_ARENA_SIZE];
} MP_MEMSPACE arena_store;

static uint32_t heap_used_bytes;
static uint32_t arena_off;
static uint32_t arena_pinned;

/* ------------------------------------------------------------------------- */
/* Heap                                                                      */
/* ------------------------------------------------------------------------- */
void mp_heap_init(void)
{
    uint32_t i;
    HeapBlk *b;

    for (i = 0; i < MP_HEAP_SIZE; i++) {
        heap_store.bytes[i] = 0;
    }
    b = (HeapBlk *)heap_store.bytes;
    b->size = (uint32_t)MP_HEAP_SIZE - (uint32_t)sizeof(HeapBlk);
    b->flags = 0;
    b->magic = BLK_MAGIC;
    heap_used_bytes = 0;
}

void *mp_alloc(uint32_t size)
{
    uint32_t need;
    uint32_t off;
    uint32_t total;
    HeapBlk *b;

    if (size == 0u) {
        return NULL;
    }
    if (size > (uint32_t)MP_HEAP_SIZE - (uint32_t)sizeof(HeapBlk)) {
        return NULL;
    }

    need = (size + 7u) & ~7u;
    if (need < 8u) {
        need = 8u;
    }

    off = 0;
    while (off + (uint32_t)sizeof(HeapBlk) <= (uint32_t)MP_HEAP_SIZE) {
        b = (HeapBlk *)(heap_store.bytes + off);
        if (b->magic != BLK_MAGIC) {
            break;
        }
        total = (uint32_t)sizeof(HeapBlk) + b->size;
        if (total < (uint32_t)sizeof(HeapBlk) ||
            off + total > (uint32_t)MP_HEAP_SIZE) {
            break;
        }
        if (!(b->flags & BLK_USED) && b->size >= need) {
            /* Split if the remainder can hold a header plus 8 payload bytes. */
            if (b->size - need >= (uint32_t)sizeof(HeapBlk) + 8u) {
                HeapBlk *nb = (HeapBlk *)(heap_store.bytes + off +
                                          (uint32_t)sizeof(HeapBlk) + need);
                nb->size = b->size - need - (uint32_t)sizeof(HeapBlk);
                nb->flags = 0;
                nb->magic = BLK_MAGIC;
                b->size = need;
            }
            b->flags = BLK_USED;
            heap_used_bytes += b->size;
            return (void *)(heap_store.bytes + off + (uint32_t)sizeof(HeapBlk));
        }
        off += total;
    }
    return NULL;
}

/* Merge adjacent free blocks by walking the whole heap once. */
static void heap_coalesce(void)
{
    uint32_t off;
    uint32_t total;
    uint32_t ntotal;
    HeapBlk *b;
    HeapBlk *nb;

    off = 0;
    while (off + (uint32_t)sizeof(HeapBlk) <= (uint32_t)MP_HEAP_SIZE) {
        b = (HeapBlk *)(heap_store.bytes + off);
        if (b->magic != BLK_MAGIC) {
            break;
        }
        total = (uint32_t)sizeof(HeapBlk) + b->size;
        if (total < (uint32_t)sizeof(HeapBlk) ||
            off + total > (uint32_t)MP_HEAP_SIZE) {
            break;
        }
        if (!(b->flags & BLK_USED) &&
            off + total + (uint32_t)sizeof(HeapBlk) <= (uint32_t)MP_HEAP_SIZE) {
            nb = (HeapBlk *)(heap_store.bytes + off + total);
            if (nb->magic == BLK_MAGIC && !(nb->flags & BLK_USED)) {
                ntotal = (uint32_t)sizeof(HeapBlk) + nb->size;
                if (ntotal >= (uint32_t)sizeof(HeapBlk) &&
                    off + total + ntotal <= (uint32_t)MP_HEAP_SIZE) {
                    b->size += ntotal;
                    nb->magic = 0;
                    continue; /* try to merge the next block too */
                }
            }
        }
        off += total;
    }
}

void mp_free(void *p)
{
    mp_uintptr_t base;
    mp_uintptr_t addr;
    uint32_t off;
    HeapBlk *b;

    if (p == NULL) {
        return;
    }
    base = (mp_uintptr_t)(void *)heap_store.bytes;
    addr = (mp_uintptr_t)p;
    if (addr < base + (mp_uintptr_t)sizeof(HeapBlk) ||
        addr >= base + (mp_uintptr_t)MP_HEAP_SIZE) {
        return;
    }
    if (((addr - base) & 7u) != 0u) {
        return;
    }
    off = (uint32_t)(addr - base) - (uint32_t)sizeof(HeapBlk);
    b = (HeapBlk *)(heap_store.bytes + off);
    if (b->magic != BLK_MAGIC || !(b->flags & BLK_USED)) {
        return;
    }
    if ((uint32_t)sizeof(HeapBlk) + b->size >
        (uint32_t)MP_HEAP_SIZE - off) {
        return;
    }
    b->flags = 0;
    if (heap_used_bytes >= b->size) {
        heap_used_bytes -= b->size;
    } else {
        heap_used_bytes = 0;
    }
    heap_coalesce();
}

/* Returns allocated user payload bytes (rounded to 8-byte granularity). */
uint32_t mp_heap_used(void)
{
    return heap_used_bytes;
}

uint32_t mp_heap_total(void)
{
    return (uint32_t)MP_HEAP_SIZE;
}

/* ------------------------------------------------------------------------- */
/* AST arena                                                                 */
/* ------------------------------------------------------------------------- */
void mp_arena_reset(void)
{
    arena_off = 0;
    arena_pinned = 0;
}

uint32_t mp_arena_mark(void)
{
    return arena_off;
}

/* A function can escape through a container, callback, or nested exec().
 * Keep its entire parse unit until soft reset, even after a later error. */
void mp_arena_pin(void)
{
    arena_pinned = arena_off;
}

void mp_arena_rewind(uint32_t mark)
{
    arena_off = mark < arena_pinned ? arena_pinned : mark;
}

void *mp_arena_alloc(uint32_t size)
{
    uint32_t need;

    if (size == 0u) {
        if (arena_off <= (uint32_t)MP_ARENA_SIZE) {
            return (void *)(arena_store.bytes + arena_off);
        }
        return NULL;
    }
    if (size > (uint32_t)MP_ARENA_SIZE) {
        return NULL;
    }
    need = (size + 7u) & ~7u;
    if (need > (uint32_t)MP_ARENA_SIZE - arena_off) {
        return NULL;
    }
    {
        void *p = (void *)(arena_store.bytes + arena_off);
        arena_off += need;
        return p;
    }
}

char *mp_arena_strndup(const char *s, uint16_t n)
{
    char *p;
    uint16_t i;

    p = (char *)mp_arena_alloc((uint32_t)n + 1u);
    if (p == NULL) {
        return NULL;
    }
    for (i = 0; i < n; i++) {
        if (s != NULL && s[i] != '\0') {
            p[i] = s[i];
        } else {
            p[i] = '\0';
        }
    }
    p[n] = '\0';
    return p;
}

