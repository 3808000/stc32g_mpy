/*
 * STC32G144K246 MicroPython-compatible firmware
 * Common runtime types, object model and public API.
 *
 * Target constraints:
 *   - SDCC mcs251: int is 16-bit, long is 32-bit, pointers are 24-bit, big-endian.
 *   - No 64-bit arithmetic, no stdio/malloc in the core.
 *   - All lengths are 16-bit unless noted.
 */
#ifndef MPY_H
#define MPY_H

#include <stdint.h>
#include <stddef.h>
#include "mpy_config.h"

#define MP_MESSAGE(symbol, text) extern const char symbol[];
#include "mp_messages.def"
#undef MP_MESSAGE

/* Keil C251 functions use static overlayable locals by default; recursive or
 * re-entrant entry points must be marked.  Empty on SDCC / host builds. */
#if defined(__C251__)
#define MP_REENTRANT reentrant
#else
#define MP_REENTRANT
#endif

typedef int32_t  mp_int_t;
typedef uint32_t mp_uint_t;

/* ------------------------------------------------------------------------- */
/* Runtime limits                                                            */
/* ------------------------------------------------------------------------- */
#define MP_MAX_DEPTH     24
#define MP_MAX_GLOBALS   128
#define MP_MAX_LOCALS    24
#define MP_MAX_ARGS      16
#define MP_ARENA_SIZE    49152u   /* AST + identifier/string arena (XRAM) */
#define MP_HEAP_SIZE     49152u   /* runtime object heap (XRAM) */

/* ------------------------------------------------------------------------- */
/* Value tags                                                                */
/* ------------------------------------------------------------------------- */
enum {
    MP_NONE = 0,
    MP_BOOL,
    MP_INT,
    MP_FLOAT,
    MP_STR,
    MP_LIST,
    MP_TUPLE,
    MP_DICT,
    MP_FUNC,
    MP_NATIVE,
    MP_MODULE,
    MP_RANGE,
    MP_INSTANCE,
    MP_METHOD,
    MP_BYTES,
    MP_FILE,
    MP_OSERROR
};

/* ------------------------------------------------------------------------- */
/* Base object and value                                                     */
/* ------------------------------------------------------------------------- */
typedef struct MpObj {
    uint16_t ref;    /* 0xFFFF => statically allocated, never freed */
    uint8_t  type;
} MpObj;

typedef struct MpValue {
    uint8_t type;
    union {
        mp_int_t i;      /* MP_BOOL / MP_INT */
        float    f;      /* MP_FLOAT */
        void    *p;      /* MP_STR / MP_LIST / ... */
    } u;
} MpValue;

typedef struct MpStr {
    MpObj    h;
    uint16_t len;
    char     buf[1];   /* "data" is a C251 keyword */
} MpStr;

typedef struct MpList {
    MpObj    h;
    uint16_t len;
    uint16_t cap;
    MpValue *items;
} MpList;

typedef struct MpTuple {
    MpObj    h;
    uint16_t len;
    MpValue  items[1];
} MpTuple;

typedef struct MpDictEnt {
    MpValue key;
    MpValue val;
} MpDictEnt;

typedef struct MpDict {
    MpObj      h;
    uint16_t   len;
    uint16_t   cap;
    MpDictEnt *ents;
} MpDict;

typedef struct MpRange {
    MpObj    h;
    mp_int_t start;
    mp_int_t stop;
    mp_int_t step;
} MpRange;

struct MpNode;

typedef struct MpFunc {
    MpObj          h;
    struct MpNode *def;    /* N_DEF node in AST arena */
} MpFunc;

/* Argument bundle passed to native functions. All arrays are borrowed. */
typedef struct MpCall {
    uint16_t       nargs;
    MpValue       *args;
    uint16_t       nkw;
    const char   **kwnames;
    MpValue       *kwvals;
    uint8_t        has_self;
    MpValue        self;
} MpCall;

typedef MpValue (*MpNativeFn)(const MpCall *call);

typedef struct MpNative {
    MpObj      h;
    MpNativeFn fn;
} MpNative;

typedef struct MpModule MpModule;

/* Callables are immutable objects in flash. Keep data attributes separate so
 * native entries need neither placeholder constants nor heap wrappers. */
typedef struct MpModuleEnt {
    const char *name;
    MpNative    native;
} MpModuleEnt;

/* C251 cannot use designated union initializers. Strings and submodules
 * share a data pointer, kept separate from all function pointers. */
typedef struct MpModuleAttr {
    const char *name;
    uint8_t     type;
    mp_int_t    i;
    float       f;
    const void *ptr;
} MpModuleAttr;

#define MP_ENT_INT_(n_, v_)    { (n_), MP_INT, (v_), 0.0f, NULL }
#define MP_ENT_FLOAT_(n_, v_)  { (n_), MP_FLOAT, 0, (v_), NULL }
#define MP_ENT_BOOL_(n_, v_)   { (n_), MP_BOOL, ((v_) != 0), 0.0f, NULL }
#define MP_ENT_STR_(n_, v_)    { (n_), MP_STR, 0, 0.0f, (v_) }
#define MP_ENT_MODULE_(n_, m_) { (n_), MP_MODULE, 0, 0.0f, (m_) }
#define MP_ENT_NATIVE_(n_, f_) { (n_), { MP_STATIC_OBJ_INIT(MP_NATIVE), (f_) } }

struct MpModule {
    MpObj                h;
    const char          *name;
    const MpModuleEnt   *ents;
    uint16_t             nents;
    const MpModuleAttr  *attrs;
    uint16_t             nattrs;
    MpNativeFn           ctor;    /* non-NULL => module/class object is callable */
};

/* Native hardware/object classes */
enum {
    MP_CLS_PIN = 1,
    MP_CLS_ADC,
    MP_CLS_PWM,
    MP_CLS_UART,
    MP_CLS_SPI,
    MP_CLS_I2C,
    MP_CLS_TIMER
};

typedef struct MpInstance {
    MpObj    h;
    uint8_t  cls;
    uint8_t  flags;
    mp_int_t a;
    mp_int_t b;
    mp_int_t c;
    mp_int_t d;
} MpInstance;

typedef struct MpMethod {
    MpObj      h;
    MpNativeFn fn;
    MpValue    self;
} MpMethod;

/* Static module/object initializer (never freed). */
#define MP_STATIC_OBJ_INIT(type_) { 0xFFFFu, (type_) }

#define MP_STATIC_MODULE(name_, ents_, n_, ctor_) \
    { MP_STATIC_OBJ_INIT(MP_MODULE), (name_), (ents_), (n_), NULL, 0, (ctor_) }

#define MP_MODULE_WITH_ATTRS(name_, ents_, n_, attrs_, ctor_) \
    { MP_STATIC_OBJ_INIT(MP_MODULE), (name_), (ents_), (n_), (attrs_), \
      (uint16_t)(sizeof(attrs_) / sizeof((attrs_)[0])), (ctor_) }

/* ------------------------------------------------------------------------- */
/* Value constructors / refcounting                                          */
/* ------------------------------------------------------------------------- */
MpValue mp_none(void);
MpValue mp_bool(int b);
MpValue mp_int(mp_int_t i);
MpValue mp_float(float f);

MpValue mp_retain(MpValue v);
void    mp_release(MpValue v);

/* Fill all len bytes before publishing the returned string. */
MpValue mp_str_alloc(uint16_t len);
MpValue mp_str_new(const char *s, uint16_t len);
MpValue mp_str_cstr(const char *s);
MpValue mp_bytes_new(const char *s, uint16_t len);
int mp_utf8_valid(const uint8_t *p, uint16_t len);
int mp_oserror_attr(MpValue v, const char *name, MpValue *out);

MpValue mp_list_new(uint16_t cap);
int     mp_list_append(MpValue list, MpValue item); /* retains item */
int     mp_list_set(MpValue list, uint16_t idx, MpValue item); /* retains; idx < len */

MpValue mp_tuple_new(uint16_t len);
MpValue mp_dict_new(void);
int     mp_dict_set(MpValue dict, MpValue key, MpValue val); /* retains both */
int     mp_dict_get(MpValue dict, MpValue key, MpValue *out); /* retains out if found */
int     mp_dict_del(MpValue dict, MpValue key);

MpValue mp_range_new(mp_int_t start, mp_int_t stop, mp_int_t step);
MpValue mp_func_new(struct MpNode *def);
const MpNative *mp_native_lookup(const MpModuleEnt *ents, uint16_t count,
                                 const char *name);
MpValue mp_method_new(MpNativeFn fn, MpValue self); /* retains self */
MpValue mp_instance_new(uint8_t cls);

/* ------------------------------------------------------------------------- */
/* Generic helpers                                                           */
/* ------------------------------------------------------------------------- */
int     mp_truthy(MpValue v);
int     mp_equal(MpValue a, MpValue b);
int     mp_compare(MpValue a, MpValue b, uint8_t op, int *out);
/* op is AST OP_EQ/OP_NE/OP_LT/...; returns 1 and sets *out, or 0 + error. */

MpValue mp_to_str(MpValue v);   /* Python str(v), owned */
MpValue mp_to_repr(MpValue v);  /* Python repr(v), owned */
int     mp_to_int(MpValue v, mp_int_t *out);
int     mp_to_float(MpValue v, float *out);
uint8_t mp_float_class(float f); /* finite, +inf, -inf, nan */
const char *mp_parse_exponent(const char **cursor, float *value);
const char *mp_type_name(uint8_t type);

mp_int_t mp_seq_len(MpValue v);          /* -1 if unsupported */
int      mp_seq_get(MpValue v, mp_int_t idx, MpValue *out); /* handles negative idx */

/* Format helpers (no printf in core). */
uint16_t mp_fmt_int(char *buf, uint16_t size, mp_int_t v, uint8_t base, uint8_t prefix);
uint16_t mp_fmt_float(char *buf, uint16_t size, float v);

/* ------------------------------------------------------------------------- */
/* Memory: heap + AST arena                                                  */
/* ------------------------------------------------------------------------- */
void    mp_heap_init(void);
void   *mp_alloc(uint32_t size);
void    mp_free(void *p);
uint32_t mp_heap_used(void);
uint32_t mp_heap_total(void);

void    mp_arena_reset(void);
uint32_t mp_arena_mark(void);
void    mp_arena_pin(void);
void    mp_arena_rewind(uint32_t mark);
void   *mp_arena_alloc(uint32_t size);
char   *mp_arena_strndup(const char *s, uint16_t n);

/* ------------------------------------------------------------------------- */
/* Globals / builtins / modules                                              */
/* ------------------------------------------------------------------------- */
void mp_globals_init(void);
void mp_globals_clear(void);
int  mp_global_set(const char *name, MpValue v);   /* retains v; returns 0 ok */
int  mp_global_get(const char *name, MpValue *out);/* retains out; returns 1 found */
int  mp_builtin_get(const char *name, MpValue *out);/* retains out; returns 1 found */
int  mp_import_module(const char *name, MpValue *out);/* retains out; 0 ok, -1 err */
MpNativeFn mp_method_lookup(MpValue obj, const char *name);
MpNativeFn mp_machine_method_lookup(uint8_t cls, const char *name);

/* ------------------------------------------------------------------------- */
/* Errors and execution                                                      */
/* ------------------------------------------------------------------------- */
extern uint8_t  mp_error;
extern char     mp_error_msg[96];
extern uint16_t mp_error_line;
extern volatile uint8_t mp_interrupt;   /* set from ISR/console on Ctrl-C */

void mp_error_set(const char *msg);
void mp_error_set2(const char *a, const char *b);
void mp_error_set_line(uint16_t line, const char *msg);
void mp_error_clear(void);

/* Parser error state (filled by mp_parse). */
extern char     mp_parse_error[96];
extern uint16_t mp_parse_errline;
struct MpNode *mp_parse(const char *src) MP_REENTRANT;

void mp_init(void) MP_REENTRANT;
void mp_soft_reset(void) MP_REENTRANT;

/* Parse and execute source in the module/global scope.
 * Returns 0 on success, -1 on error (mp_error_msg / mp_error_line set). */
int mp_exec_source(const char *src) MP_REENTRANT;

/* Parse and evaluate a single expression; returns owned value, or mp_none()
 * with mp_error set on failure. */
MpValue mp_eval_source(const char *src) MP_REENTRANT;
/* Execute statements or return a single expression for friendly REPL echo. */
MpValue mp_repl_source(const char *src) MP_REENTRANT;

/* Execute an already parsed program/statement list (used by exec). */
int mp_exec_program(struct MpNode *prog) MP_REENTRANT;

/* Invoke a zero-argument callable from native code (used by timer callbacks).
 * Result is owned by the caller via *out. */
void mp_call_value(MpValue fn, MpValue *out) MP_REENTRANT;

/* Poll pending timer interrupts and dispatch Python callbacks (main context). */
void mp_machine_poll_timers(void) MP_REENTRANT;
void mp_machine_soft_reset(void);

/* W25Q64-backed flat filesystem: mount defaults and run main.py at boot. */
void mp_fs_boot(void);

/* Builtins / modules entry points (implemented in mp_builtins.c / mp_machine.c). */
extern const MpModule mp_module_machine;
extern const MpModule mp_module_time;
extern const MpModule mp_module_sys;
extern const MpModule mp_module_fs;
#if MP_ENABLE_MATH
extern const MpModule mp_module_math;
#endif
#if MP_ENABLE_GC
extern const MpModule mp_module_gc;
#endif
#if MP_ENABLE_OS
extern const MpModule mp_module_os;
#endif

/* Builtin initialization (currently stateless; called from mp_init). */
void mp_builtins_init(void);

#endif /* MPY_H */
