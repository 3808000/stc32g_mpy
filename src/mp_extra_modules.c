/*
 * time / math / sys / gc / os modules for the STC32G144K246
 * MicroPython-compatible firmware.
 *
 * Compact variant: positional arguments only. The math module is implemented
 * in portable single-precision C without <math.h>/libm, including a bounded
 * fmod that handles large exponents, negative divisors and tiny divisors.
 */
#include "mpy.h"
#include "mp_hal.h"
#include "mp_vfs.h"


#define ARR_LEN(a) ((uint16_t)(sizeof(a) / sizeof((a)[0])))

static MpValue fail(const char *msg)
{
    mp_error_set(msg);
    return mp_none();
}

/* Read one positional numeric argument as a float. */
static int num_arg(const MpCall *call, float *out)
{
    if (call->nargs < 1)
        return 0;
    return mp_to_float(call->args[0], out);
}

/* Read one positional argument as a non-negative 32-bit integer. */
static int uint_arg(const MpCall *call, uint32_t *out)
{
    mp_int_t n;

    if (call->nargs < 1 || !mp_to_int(call->args[0], &n) || n < 0)
        return 0;
    *out = (uint32_t)n;
    return 1;
}

/* ------------------------------------------------------------------------- */
/* time                                                                      */
/* ------------------------------------------------------------------------- */
static MpValue time_sleep(const MpCall *call)
{
    float sec;
    uint32_t delay;

    if (!num_arg(call, &sec))
        return fail("number required");
    if (sec <= 0.0f)
        return mp_none();
    if (sec > 4294967.0f) {
        mp_hal_sleep_ms(0xFFFFFFFFu);
        return mp_none();
    }
    delay = (uint32_t)(sec * 1000.0f);
    if (delay) {
        mp_hal_sleep_ms(delay);
        return mp_none();
    }
    delay = (uint32_t)(sec * 1000000.0f);
    if (!delay)
        delay = 1;
    mp_hal_sleep_us(delay);
    return mp_none();
}

static MpValue time_sleep_ms(const MpCall *call)
{
    uint32_t ms;

    if (!uint_arg(call, &ms))
        return fail("invalid ms");
    mp_hal_sleep_ms(ms);
    return mp_none();
}

static MpValue time_sleep_us(const MpCall *call)
{
    uint32_t us;

    if (!uint_arg(call, &us))
        return fail("invalid us");
    mp_hal_sleep_us(us);
    return mp_none();
}

static MpValue time_ticks_ms(const MpCall *call)
{
    (void)call;
    return mp_int((mp_int_t)mp_hal_ticks_ms());
}

static MpValue time_ticks_us(const MpCall *call)
{
    (void)call;
    return mp_int((mp_int_t)mp_hal_ticks_us());
}

static int ticks_args(const MpCall *call, mp_int_t *a, mp_int_t *b)
{
    if (call->nargs < 2 || !mp_to_int(call->args[0], a) ||
        !mp_to_int(call->args[1], b))
        return 0;
    return 1;
}

static MpValue time_ticks_diff(const MpCall *call)
{
    mp_int_t a;
    mp_int_t b;

    if (!ticks_args(call, &a, &b))
        return fail("invalid argument");
    return mp_int((mp_int_t)((uint32_t)a - (uint32_t)b));
}

static MpValue time_ticks_add(const MpCall *call)
{
    mp_int_t a;
    mp_int_t b;

    if (!ticks_args(call, &a, &b))
        return fail("invalid argument");
    return mp_int((mp_int_t)((uint32_t)a + (uint32_t)b));
}

static MpValue time_time(const MpCall *call)
{
    (void)call;
    return mp_float((float)mp_hal_ticks_ms() / 1000.0f);
}

static const MpModuleEnt time_ents[] = {
    MP_ENT_NATIVE_("sleep",      time_sleep),
    MP_ENT_NATIVE_("sleep_ms",   time_sleep_ms),
    MP_ENT_NATIVE_("sleep_us",   time_sleep_us),
    MP_ENT_NATIVE_("ticks_ms",   time_ticks_ms),
    MP_ENT_NATIVE_("ticks_us",   time_ticks_us),
    MP_ENT_NATIVE_("ticks_add",  time_ticks_add),
    MP_ENT_NATIVE_("ticks_diff", time_ticks_diff),
    MP_ENT_NATIVE_("time",       time_time),
};

const MpModule mp_module_time =
    MP_STATIC_MODULE("time", time_ents, ARR_LEN(time_ents), NULL);

/* ------------------------------------------------------------------------- */
/* sys                                                                       */
/* ------------------------------------------------------------------------- */
static const MpModuleAttr sys_attrs[] = {
    MP_ENT_STR_("platform",       "stc32g144k246"),
    MP_ENT_STR_("version",        MP_FIRMWARE_VERSION "; STC32G MicroPython-compatible"),
    MP_ENT_STR_("implementation", "stc32g-mpy"),
    MP_ENT_STR_("byteorder",      "big"),
};

const MpModule mp_module_sys =
    MP_MODULE_WITH_ATTRS("sys", NULL, 0, sys_attrs, NULL);

#if MP_ENABLE_MATH
/* ------------------------------------------------------------------------- */
/* math                                                                      */
/* ------------------------------------------------------------------------- */
static MpValue math_sqrt(const MpCall *call)
{
    union { float f; uint32_t u; } seed;
    float x, g;
    int i;

    if (!num_arg(call, &x))
        return fail("number required");
    if (x < 0.0f)
        return fail(msg_math_domain_error);
    if (x == 0.0f || mp_float_class(x))
        return mp_float(x);
    /* Halve the unbiased exponent for a close Newton seed. Normalize
     * subnormals by 2^24 first and undo 2^12 on the seed. */
    seed.f = x;
    if (seed.u < 0x00800000UL) {
        seed.f = x * 16777216.0f;
        seed.u = (seed.u >> 1) + 0x19c00000UL;
    } else {
        seed.u = (seed.u >> 1) + 0x1fc00000UL;
    }
    g = seed.f;
    for (i = 0; i < 5; i++) {
        float ng = 0.5f * (g + x / g);
        if (ng == g)
            break;
        g = ng;
    }
    return mp_float(g);
}

static MpValue math_fabs(const MpCall *call)
{
    float x;
    if (!num_arg(call, &x))
        return fail("number required");
    if (x < 0.0f) x = -x;
    return mp_float(x);
}

static MpValue math_floor(const MpCall *call)
{
    float x;
    mp_int_t r;
    if (!num_arg(call, &x))
        return fail("number required");
    r = (mp_int_t)x;
    if ((float)r > x) r--;
    return mp_int(r);
}

static MpValue math_ceil(const MpCall *call)
{
    float x;
    mp_int_t r;
    if (!num_arg(call, &x))
        return fail("number required");
    r = (mp_int_t)x;
    if ((float)r < x) r++;
    return mp_int(r);
}

static MpValue math_trunc(const MpCall *call)
{
    float x;
    if (!num_arg(call, &x))
        return fail("number required");
    return mp_int((mp_int_t)x);
}

/* Compact single-precision math helpers; no libm dependency. */
#define MP_PI      3.14159265358979f
#define MP_TWO_PI  6.28318530717959f
#define MP_HALF_PI 1.57079632679490f
#define MP_LN2     0.693147180559945f

static float f_sin(float x)
{
    float x2, r;
    float q;
    mp_int_t k;

    q = x / MP_TWO_PI;
    if (q > 1000000.0f) q = 1000000.0f;
    if (q < -1000000.0f) q = -1000000.0f;
    k = (mp_int_t)q;
    x -= (float)k * MP_TWO_PI;
    if (x > MP_PI) x -= MP_TWO_PI;
    if (x < -MP_PI) x += MP_TWO_PI;
    if (x > MP_HALF_PI) x = MP_PI - x;
    else if (x < -MP_HALF_PI) x = -MP_PI - x;
    x2 = x * x;
    r = x * (1.0f - x2 * (0.166666667f - x2 * (0.00833333333f -
            x2 * (0.000198412698f - x2 * (0.00000275573192f -
            x2 * 0.0000000250521084f)))));
    return r;
}

static float f_cos(float x)
{
    return f_sin(x + MP_HALF_PI);
}

static float f_exp(float x)
{
    float r, term, sum, scale;
    mp_int_t k, i;

    if (x > 88.0f) return 3.4028234e38f;
    if (x < -88.0f) return 0.0f;
    k = (mp_int_t)(x / MP_LN2);
    r = x - (float)k * MP_LN2;
    if (r > MP_LN2 * 0.5f) {
        r -= MP_LN2;
        k++;
    }
    term = 1.0f;
    sum = 1.0f;
    for (i = 1; i <= 10; i++) {
        term = term * r / (float)i;
        sum += term;
    }
    scale = 1.0f;
    if (k >= 0) {
        for (i = 0; i < k && i < 127; i++) scale *= 2.0f;
    } else {
        for (i = 0; i > k && i > -127; i--) scale *= 0.5f;
    }
    return sum * scale;
}

static float f_log(float x)
{
    float z, z2, sum;
    mp_int_t e = 0;

    if (x > 3.4028234e38f) return 88.7228391f;
    if (x < 1.0e-30f) return -69.0775528f;
    while (x >= 2.0f) { x *= 0.5f; e++; }
    while (x < 1.0f) { x *= 2.0f; e--; }
    z = (x - 1.0f) / (x + 1.0f);
    z2 = z * z;
    sum = 1.0f + z2 * (0.333333333f + z2 * (0.2f + z2 * (0.142857143f +
          z2 * (0.111111111f + z2 * 0.0909090909f))));
    return 2.0f * z * sum + (float)e * MP_LN2;
}

static MpValue math_pow(const MpCall *call)
{
    float x, y, r;
    mp_int_t iy;
    int neg = 0;

    if (call->nargs < 2 || !mp_to_float(call->args[0], &x) ||
        !mp_to_float(call->args[1], &y))
        return fail("number required");
    if (y == 0.0f) return mp_float(1.0f);
    if (x == 0.0f) {
        if (y < 0.0f) return fail(msg_math_domain_error);
        return mp_float(0.0f);
    }
    if (x < 0.0f) {
        if (y > 2147483647.0f || y < -2147483647.0f)
            return fail(msg_math_domain_error);
        iy = (mp_int_t)y;
        if ((float)iy != y) return fail(msg_math_domain_error);
        neg = (iy & 1) != 0;
        x = -x;
    }
    r = f_exp(y * f_log(x));
    if (neg) r = -r;
    return mp_float(r);
}

static MpValue math_fmod(const MpCall *call)
{
    union {
        float f;
        uint32_t u;
    } ux, uy;
    float x, y;
    uint32_t ix, iy;
    int16_t ex, ey, sh;
    uint8_t sx;

    if (call->nargs < 2 || !mp_to_float(call->args[0], &x) ||
        !mp_to_float(call->args[1], &y))
        return fail("number required");
    if (y == 0.0f)
        return fail(msg_math_domain_error);

    ux.f = x;
    uy.f = y;
    sx = (uint8_t)(ux.u >> 31);
    ix = ux.u & 0x7fffffffu;
    iy = uy.u & 0x7fffffffu;

    if (ix >= 0x7f800000u || iy > 0x7f800000u)
        return fail(msg_math_domain_error);
    if (iy == 0x7f800000u)
        return mp_float(x);
    if (ix < iy)
        return mp_float(x);
    if (ix == iy)
        return mp_float(0.0f);

    /* Normalize both magnitudes to 24-bit mantissas (ex/ey are biased). */
    ex = (int16_t)(ix >> 23);
    ey = (int16_t)(iy >> 23);
    if (ex == 0) {
        ex = 1;
        while ((ix & 0x800000u) == 0u) {
            ix <<= 1;
            ex--;
        }
    } else {
        ix = (ix & 0x7fffffu) | 0x800000u;
    }
    if (ey == 0) {
        ey = 1;
        while ((iy & 0x800000u) == 0u) {
            iy <<= 1;
            ey--;
        }
    } else {
        iy = (iy & 0x7fffffu) | 0x800000u;
    }

    /* Align exponents and subtract; bounded by the exponent difference. */
    while (ex > ey) {
        if (ix >= iy) {
            ix -= iy;
            if (ix == 0u)
                return mp_float(0.0f);
        }
        ix <<= 1;
        ex--;
    }
    if (ix >= iy) {
        ix -= iy;
        if (ix == 0u)
            return mp_float(0.0f);
    }

    while ((ix & 0x800000u) == 0u) {
        ix <<= 1;
        ex--;
    }
    if (ex > 0) {
        ix = (ix - 0x800000u) | ((uint32_t)ex << 23);
    } else {
        sh = (int16_t)(1 - ex);
        if (sh >= 32)
            ix = 0u;
        else
            ix >>= (uint8_t)sh;
    }
    if (sx)
        ix |= 0x80000000u;
    ux.u = ix;
    return mp_float(ux.f);
}

static MpValue math_sin(const MpCall *call)
{
    float x;
    if (!num_arg(call, &x)) return fail("number required");
    return mp_float(f_sin(x));
}

static MpValue math_cos(const MpCall *call)
{
    float x;
    if (!num_arg(call, &x)) return fail("number required");
    return mp_float(f_cos(x));
}

static MpValue math_tan(const MpCall *call)
{
    float x;
    if (!num_arg(call, &x)) return fail("number required");
    return mp_float(f_sin(x) / f_cos(x));
}

static MpValue math_exp(const MpCall *call)
{
    float x;
    if (!num_arg(call, &x)) return fail("number required");
    return mp_float(f_exp(x));
}

static MpValue math_log(const MpCall *call)
{
    float x;
    if (!num_arg(call, &x)) return fail("number required");
    if (x <= 0.0f) return fail(msg_math_domain_error);
    return mp_float(f_log(x));
}

static MpValue math_log10(const MpCall *call)
{
    float x;
    if (!num_arg(call, &x)) return fail("number required");
    if (x <= 0.0f) return fail(msg_math_domain_error);
    return mp_float(f_log(x) / 2.302585093f);
}

static MpValue math_radians(const MpCall *call)
{
    float x;
    if (!num_arg(call, &x)) return fail("number required");
    return mp_float(x * (MP_PI / 180.0f));
}

static MpValue math_degrees(const MpCall *call)
{
    float x;
    if (!num_arg(call, &x)) return fail("number required");
    return mp_float(x * (180.0f / MP_PI));
}

static MpValue math_isfinite(const MpCall *call)
{
    float x;
    if (!num_arg(call, &x)) return fail("number required");
    return mp_bool(mp_float_class(x) == 0u);
}

static MpValue math_isnan(const MpCall *call)
{
    float x;
    if (!num_arg(call, &x)) return fail("number required");
    return mp_bool(mp_float_class(x) == 3u);
}

static const MpModuleAttr math_attrs[] = {
    MP_ENT_FLOAT_("pi", 3.14159265f),
    MP_ENT_FLOAT_("e",  2.71828183f),
};

static const MpModuleEnt math_ents[] = {
    MP_ENT_NATIVE_("sqrt",  math_sqrt),
    MP_ENT_NATIVE_("fabs",  math_fabs),
    MP_ENT_NATIVE_("floor", math_floor),
    MP_ENT_NATIVE_("ceil",  math_ceil),
    MP_ENT_NATIVE_("trunc", math_trunc),
    MP_ENT_NATIVE_("pow",   math_pow),
    MP_ENT_NATIVE_("fmod",  math_fmod),
    MP_ENT_NATIVE_("sin",   math_sin),
    MP_ENT_NATIVE_("cos",   math_cos),
    MP_ENT_NATIVE_("tan",   math_tan),
    MP_ENT_NATIVE_("exp",   math_exp),
    MP_ENT_NATIVE_("log",   math_log),
    MP_ENT_NATIVE_("log10", math_log10),
    MP_ENT_NATIVE_("radians", math_radians),
    MP_ENT_NATIVE_("degrees", math_degrees),
    MP_ENT_NATIVE_("isfinite", math_isfinite),
    MP_ENT_NATIVE_("isnan", math_isnan),
};

const MpModule mp_module_math =
    MP_MODULE_WITH_ATTRS("math", math_ents, ARR_LEN(math_ents), math_attrs, NULL);
#endif /* MP_ENABLE_MATH */

#if MP_ENABLE_GC
/* ------------------------------------------------------------------------- */
/* gc                                                                        */
/* ------------------------------------------------------------------------- */
static MpValue gc_collect(const MpCall *call)
{
    (void)call;
    return mp_none();
}

static MpValue gc_mem_free(const MpCall *call)
{
    (void)call;
    return mp_int((mp_int_t)(MP_HEAP_SIZE - mp_heap_used()));
}

static MpValue gc_mem_alloc(const MpCall *call)
{
    (void)call;
    return mp_int((mp_int_t)mp_heap_used());
}

static MpValue gc_noop(const MpCall *call)
{
    (void)call;
    return mp_none();
}

static const MpModuleEnt gc_ents[] = {
    MP_ENT_NATIVE_("collect",   gc_collect),
    MP_ENT_NATIVE_("mem_free",  gc_mem_free),
    MP_ENT_NATIVE_("mem_alloc", gc_mem_alloc),
    MP_ENT_NATIVE_("enable",    gc_noop),
    MP_ENT_NATIVE_("disable",   gc_noop),
    MP_ENT_NATIVE_("threshold", gc_noop),
};

const MpModule mp_module_gc =
    MP_STATIC_MODULE("gc", gc_ents, ARR_LEN(gc_ents), NULL);
#endif /* MP_ENABLE_GC */

#if MP_ENABLE_OS
/* ------------------------------------------------------------------------- */
/* os                                                                        */
/* ------------------------------------------------------------------------- */
#if !MP_ENABLE_VFS
static MpValue os_call_fs(const char *name, const MpCall *call)
{
    const MpNative *fn = mp_native_lookup(mp_module_fs.ents, mp_module_fs.nents, name);
    if (fn != NULL) return fn->fn(call);
    return mp_none();
}

#endif

static MpValue os_uname(const MpCall *call)
{
    static const char *const parts[5] = {
        "stc32g", "stc32g144k246", MP_FIRMWARE_VERSION,
        "stc32g-mpy", "STC32G144K246"
    };
    MpValue tv;
    MpTuple *tp;
    uint16_t i;

    (void)call;
    tv = mp_tuple_new(5u);
    if (tv.type != MP_TUPLE)
        return mp_none();
    tp = (MpTuple *)tv.u.p;
    for (i = 0; i < 5u; i++) {
        tp->items[i] = mp_str_cstr(parts[i]);
        if (tp->items[i].type != MP_STR) {
            mp_release(tv);
            return mp_none();
        }
    }
    return tv;
}

#if !MP_ENABLE_VFS
static MpValue os_listdir(const MpCall *call)
{
    MpValue r = os_call_fs("list", call);
    if (r.type != MP_LIST) {
        mp_release(r);
        mp_error_clear();
        return mp_list_new(1u);
    }
    return r;
}

static MpValue os_remove(const MpCall *call)
{
    return os_call_fs("remove", call);
}

static MpValue os_getcwd(const MpCall *call)
{
    (void)call;
    return mp_str_cstr("/");
}

#endif

static const MpModuleAttr os_attrs[] = {
    MP_ENT_STR_("sep", "/"),
};

static const MpModuleEnt os_ents[] = {
    MP_ENT_NATIVE_("uname",   os_uname),
#if MP_ENABLE_VFS
    MP_ENT_NATIVE_("listdir",  mp_os_listdir),
    MP_ENT_NATIVE_("ilistdir", mp_os_ilistdir),
    MP_ENT_NATIVE_("stat",     mp_os_stat),
    MP_ENT_NATIVE_("statvfs",  mp_os_statvfs),
    MP_ENT_NATIVE_("getcwd",   mp_os_getcwd),
    MP_ENT_NATIVE_("chdir",    mp_os_chdir),
    MP_ENT_NATIVE_("mkdir",    mp_os_mkdir),
    MP_ENT_NATIVE_("rmdir",    mp_os_rmdir),
    MP_ENT_NATIVE_("rename",   mp_os_rename),
    MP_ENT_NATIVE_("remove",   mp_os_remove),
    MP_ENT_NATIVE_("unlink",   mp_os_remove),
    MP_ENT_NATIVE_("sync",     mp_os_sync),
#else
    MP_ENT_NATIVE_("listdir", os_listdir),
    MP_ENT_NATIVE_("remove",  os_remove),
    MP_ENT_NATIVE_("unlink",  os_remove),
    MP_ENT_NATIVE_("getcwd",  os_getcwd),
#endif
};

const MpModule mp_module_os =
    MP_MODULE_WITH_ATTRS("os", os_ents, ARR_LEN(os_ents), os_attrs, NULL);
#endif /* MP_ENABLE_OS */
