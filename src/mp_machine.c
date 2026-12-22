/*
 * machine module for STC32G144K246 MicroPython-compatible firmware.
 *
 * Compact implementation of Pin, ADC, PWM and UART on top of mp_hal.h.
 * No STC headers are included; this file builds for both the host simulator
 * and SDCC mcs251.
 */
#include "mpy.h"
#include "mp_hal.h"

#define ARR_LEN(a) ((uint16_t)(sizeof(a) / sizeof((a)[0])))

/* Used by the multi-return functions to share one result epilogue. */
#define FAIL_OUT(msg) do { mp_error_set(msg); goto out; } while (0)

/* ------------------------------------------------------------------------- */
/* Shared helpers                                                            */
/* ------------------------------------------------------------------------- */
static MpValue fail(const char *msg)
{
    mp_error_set(msg);
    return mp_none();
}

static int str_eq(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static int kw_get_val(const MpCall *call, const char *name, MpValue *out)
{
    uint16_t i;

    for (i = 0; i < call->nkw; i++) {
        if (call->kwnames[i] && str_eq(call->kwnames[i], name)) {
            *out = call->kwvals[i];
            return 1;
        }
    }
    return 0;
}

static int arg_get(const MpCall *call, uint16_t pos, const char *kwname,
                   MpValue *out)
{
    if (pos < call->nargs) {
        *out = call->args[pos];
        return 1;
    }
    return kw_get_val(call, kwname, out);
}

/* 1 = value converted, 0 = absent, -1 = conversion failed. */
static int int_arg(const MpCall *call, uint16_t pos, const char *kwname,
                   mp_int_t *out)
{
    MpValue v;

    if (!arg_get(call, pos, kwname, &v))
        return 0;
    return mp_to_int(v, out) ? 1 : -1;
}

static int kw_int(const MpCall *call, const char *kwname, mp_int_t *out)
{
    MpValue v;

    if (!kw_get_val(call, kwname, &v))
        return 0;
    return mp_to_int(v, out) ? 1 : -1;
}

/* Convert positional argument 0; returns 1 ok, 0 absent, -1 failed. */
static int arg0_int(const MpCall *call, mp_int_t *out)
{
    if (call->nargs == 0)
        return 0;
    return mp_to_int(call->args[0], out) ? 1 : -1;
}

/* Accept only 0/1 for GPIO levels. */
static int to_level(const MpValue *v, uint8_t *out)
{
    mp_int_t n;

    if (v->type != MP_INT && v->type != MP_BOOL)
        return 0;
    n = v->u.i;
    if (n != 0 && n != 1)
        return 0;
    *out = (uint8_t)n;
    return 1;
}

/* ------------------------------------------------------------------------- */
/* Pin parsing                                                               */
/* ------------------------------------------------------------------------- */
/*
 * Accepted forms:
 *   - int 0..95: encoded pin id (port * 8 + bitno)
 *   - "P52", "P5.2", "p5.2":  port 5 bit 2 -> 42
 *   - "PA3", "PB7":           port 10/11
 *   - "P10.4", "P11.4":       port 10/11 (encoded 10 = A, 11 = B)
 */
static int parse_pin_str(const char *p, uint16_t len, uint16_t *out)
{
    uint16_t i = 1;
    uint8_t port;
    uint8_t b;

    if (len < 2 || (p[0] != 'P' && p[0] != 'p'))
        return 0;

    if (p[i] == 'A' || p[i] == 'a') {
        port = 10;
        i++;
    } else if (p[i] == 'B' || p[i] == 'b') {
        port = 11;
        i++;
    } else if (p[i] == '1' && i + 2u < len &&
               (p[i + 1] == '0' || p[i + 1] == '1') && p[i + 2] == '.') {
        port = (uint8_t)(10 + (p[i + 1] - '0'));
        i += 3;
    } else if (p[i] >= '0' && p[i] <= '9') {
        port = (uint8_t)(p[i] - '0');
        i++;
    } else {
        return 0;
    }

    if (i < len && p[i] == '.')
        i++;
    if (i >= len)
        return 0;

    b = (uint8_t)(p[i++] - '0');
    if (b > 7 || i != len)
        return 0;

    *out = (uint16_t)(port * 8u + b);
    return 1;
}

static int parse_pin(const MpValue *v, uint16_t *out)
{
    if (v->type == MP_INT || v->type == MP_BOOL) {
        mp_int_t id = v->u.i;

        if ((uint32_t)id > 95u)
            return 0;
        *out = (uint16_t)id;
        return 1;
    }
    if (v->type == MP_STR && v->u.p != NULL) {
        const MpStr *s = (const MpStr *)v->u.p;

        if (parse_pin_str(s->buf, s->len, out))
            return 1;
    }
    return 0;
}

/* Get a required pin argument at position pos or keyword kwname. */
static int pin_arg(const MpCall *call, uint16_t pos, const char *kwname,
                   uint16_t *out)
{
    MpValue v;

    if (!arg_get(call, pos, kwname, &v))
        return 0;
    return parse_pin(&v, out);
}

/* Optional pin argument; missing or None leaves *out unchanged. */
static int opt_pin_arg(const MpCall *call, uint16_t pos, const char *kwname,
                       uint16_t *out)
{
    MpValue v;

    if (!arg_get(call, pos, kwname, &v) || v.type == MP_NONE)
        return 1;
    return parse_pin(&v, out);
}

static MpInstance *get_self(const MpCall *call, uint8_t cls)
{
    MpInstance *inst;

    if (!call->has_self || call->self.type != MP_INSTANCE ||
        call->self.u.p == NULL) {
        mp_error_set("method requires instance");
        return NULL;
    }
    inst = (MpInstance *)call->self.u.p;
    if (inst->cls != cls) {
        mp_error_set("wrong instance type");
        return NULL;
    }
    return inst;
}

/* Allocate an instance with its pin/id field set. */
static MpValue new_inst(uint8_t cls, uint16_t id)
{
    MpValue v = mp_instance_new(cls);

    if (v.type != MP_INSTANCE || v.u.p == NULL) {
        mp_error_set(msg_out_of_memory);
        return mp_none();
    }
    ((MpInstance *)v.u.p)->a = (mp_int_t)id;
    return v;
}

static uint16_t clamp_duty(mp_int_t duty)
{
    if (duty < 0)
        return 0;
    if (duty > 65535)
        return 65535;
    return (uint16_t)duty;
}

/* ------------------------------------------------------------------------- */
/* Pin                                                                       */
/* ------------------------------------------------------------------------- */
static MpValue pin_ctor(const MpCall *call)
{
    uint16_t pin;
    mp_int_t mode = MP_PIN_OUT;
    mp_int_t pull = MP_PIN_PULL_NONE;
    uint8_t level = 0;
    uint8_t have_value = 0;
    int r;

    if (!pin_arg(call, 0, "id", &pin))
        return fail("invalid pin");

    r = int_arg(call, 1, "mode", &mode);
    if (r < 0 || (r > 0 && (uint32_t)mode > (uint32_t)MP_PIN_OPEN_DRAIN))
        return fail("invalid mode");
    r = int_arg(call, 2, "pull", &pull);
    if (r < 0 || (r > 0 && (uint32_t)pull > (uint32_t)MP_PIN_PULL_DOWN))
        return fail("invalid pull");

    {
        MpValue v;

        if (arg_get(call, 3, "value", &v) && v.type != MP_NONE) {
            if (!to_level(&v, &level))
                return fail("invalid value");
            have_value = 1;
        }
    }

    mp_hal_gpio_init(pin, (uint8_t)mode, (uint8_t)pull, level);
    if (have_value)
        mp_hal_gpio_write(pin, level);
    return new_inst(MP_CLS_PIN, pin);
}

static MpValue pin_value(const MpCall *call)
{
    MpInstance *inst = get_self(call, MP_CLS_PIN);
    uint8_t level;

    if (!inst)
        return mp_none();
    if (call->nargs == 0) {
        level = mp_hal_gpio_read((uint16_t)inst->a);
        return mp_int((mp_int_t)level);
    }
    if (!to_level(&call->args[0], &level))
        return fail("invalid value");
    mp_hal_gpio_write((uint16_t)inst->a, level);
    return mp_none();
}

static MpValue pin_write(const MpCall *call, uint8_t level)
{
    MpInstance *inst = get_self(call, MP_CLS_PIN);

    if (!inst)
        return mp_none();
    mp_hal_gpio_write((uint16_t)inst->a, level);
    return mp_none();
}

static MpValue pin_on(const MpCall *call)
{
    return pin_write(call, 1);
}

static MpValue pin_off(const MpCall *call)
{
    return pin_write(call, 0);
}

static MpValue pin_toggle(const MpCall *call)
{
    MpInstance *inst = get_self(call, MP_CLS_PIN);
    uint8_t level;

    if (!inst)
        return mp_none();
    level = mp_hal_gpio_read((uint16_t)inst->a) ? 0 : 1;
    mp_hal_gpio_write((uint16_t)inst->a, level);
    return mp_none();
}

static const MpModuleAttr pin_attrs[] = {
    MP_ENT_INT_("IN",          MP_PIN_IN),
    MP_ENT_INT_("OUT",         MP_PIN_OUT),
    MP_ENT_INT_("OPEN_DRAIN",  MP_PIN_OPEN_DRAIN),
    MP_ENT_INT_("PULL_NONE",   MP_PIN_PULL_NONE),
    MP_ENT_INT_("PULL_UP",     MP_PIN_PULL_UP),
    MP_ENT_INT_("PULL_DOWN",   MP_PIN_PULL_DOWN),
};

static const MpModule mp_module_pin =
    MP_MODULE_WITH_ATTRS("Pin", NULL, 0, pin_attrs, pin_ctor);

/* ------------------------------------------------------------------------- */
/* ADC                                                                       */
/* ------------------------------------------------------------------------- */
static MpValue adc_ctor(const MpCall *call)
{
    uint16_t pin;

    if (!pin_arg(call, 0, "pin", &pin))
        return fail("invalid pin");
    if (!mp_hal_adc_init(pin))
        return fail("pin does not support ADC");
    return new_inst(MP_CLS_ADC, pin);
}

static MpValue adc_value(const MpCall *call, uint8_t scale16)
{
    MpInstance *inst = get_self(call, MP_CLS_ADC);
    uint16_t raw = 0;

    if (!inst)
        return mp_none();
    if (!mp_hal_adc_read((uint16_t)inst->a, &raw))
        return fail("ADC read failed");
    if (scale16)
        raw = (uint16_t)((raw << 4) | (raw >> 8));
    return mp_int((mp_int_t)raw);
}

static MpValue adc_read_u16(const MpCall *call)
{
    return adc_value(call, 1);
}

static MpValue adc_read(const MpCall *call)
{
    return adc_value(call, 0);
}

static const MpModule mp_module_adc =
    MP_STATIC_MODULE("ADC", NULL, 0, adc_ctor);

/* ------------------------------------------------------------------------- */
/* PWM                                                                       */
/* ------------------------------------------------------------------------- */
static MpValue pwm_ctor(const MpCall *call)
{
    MpValue obj;
    uint16_t pin;
    uint16_t duty_u16;
    mp_int_t freq = 1000;
    mp_int_t duty = 0;
    int r;

    if (!pin_arg(call, 0, "pin", &pin))
        return fail("invalid pin");

    r = int_arg(call, 1, "freq", &freq);
    if (r < 0 || (r > 0 && freq < 0))
        return fail("invalid freq");
    r = int_arg(call, 2, "duty_u16", &duty);
    if (r == 0)
        r = kw_int(call, "duty", &duty);
    if (r < 0)
        return fail("invalid duty");
    duty_u16 = clamp_duty(duty);

    if (!mp_hal_pwm_init(pin, (uint32_t)freq, duty_u16))
        return fail("pin does not support PWM");

    obj = new_inst(MP_CLS_PWM, pin);
    if (obj.type == MP_INSTANCE) {
        MpInstance *inst = (MpInstance *)obj.u.p;

        inst->b = freq;
        inst->c = (mp_int_t)duty_u16;
    }
    return obj;
}

static MpValue pwm_param(const MpCall *call, uint8_t duty_mode)
{
    MpInstance *inst = get_self(call, MP_CLS_PWM);
    mp_int_t val;

    if (!inst)
        return mp_none();
    if (call->nargs == 0)
        return mp_int(duty_mode ? inst->c : inst->b);
    if (arg0_int(call, &val) < 0)
        return fail("invalid value");
    if (duty_mode) {
        val = (mp_int_t)clamp_duty(val);
        inst->c = val;
        mp_hal_pwm_set_duty((uint16_t)inst->a, (uint16_t)val);
    } else {
        if (val < 0)
            return fail("invalid freq");
        inst->b = val;
        mp_hal_pwm_set_freq((uint16_t)inst->a, (uint32_t)val);
    }
    return mp_none();
}

static MpValue pwm_freq(const MpCall *call)
{
    return pwm_param(call, 0);
}

static MpValue pwm_duty_u16(const MpCall *call)
{
    return pwm_param(call, 1);
}

static MpValue pwm_deinit(const MpCall *call)
{
    MpInstance *inst = get_self(call, MP_CLS_PWM);

    if (!inst)
        return mp_none();
    mp_hal_pwm_deinit((uint16_t)inst->a);
    return mp_none();
}

static const MpModule mp_module_pwm =
    MP_STATIC_MODULE("PWM", NULL, 0, pwm_ctor);

/* ------------------------------------------------------------------------- */
/* UART                                                                      */
/* ------------------------------------------------------------------------- */
static MpValue uart_ctor(const MpCall *call)
{
    mp_int_t id;
    mp_int_t baud = 115200;
    uint16_t tx = MP_PIN_NONE;
    uint16_t rx = MP_PIN_NONE;
    int r;

    r = int_arg(call, 0, "id", &id);
    if (r <= 0 || id < 1 || id > 8)
        return fail("invalid UART id");

    r = int_arg(call, 1, "baudrate", &baud);
    if (r == 0)
        r = kw_int(call, "baud", &baud);
    if (r < 0 || (r > 0 && baud <= 0))
        return fail("invalid baudrate");

    if (!opt_pin_arg(call, 2, "tx", &tx) || !opt_pin_arg(call, 3, "rx", &rx))
        return fail("invalid pin");

    if (!mp_hal_uart_init((uint8_t)id, (uint32_t)baud, tx, rx))
        return fail("unsupported UART pin/id");
    return new_inst(MP_CLS_UART, (uint16_t)id);
}

static MpValue uart_write(const MpCall *call)
{
    MpValue res = mp_none();
    MpInstance *inst = get_self(call, MP_CLS_UART);
    MpValue buf;
    uint8_t uart_id;

    if (!inst)
        goto out;
    if (call->nargs == 0)
        FAIL_OUT("missing data");
    buf = call->args[0];
    uart_id = (uint8_t)inst->a;

    if (buf.type == MP_STR) {
        const MpStr *s = (const MpStr *)buf.u.p;

        if (!s)
            FAIL_OUT("invalid data");
        if (s->len)
            mp_hal_uart_write(uart_id, (const uint8_t *)s->buf, s->len);
        res = mp_int((mp_int_t)s->len);
        goto out;
    }

    if (buf.type == MP_LIST || buf.type == MP_TUPLE) {
        uint8_t chunk[64];
        uint16_t clen = 0;
        uint16_t len;
        uint16_t i;
        const MpValue *items;

        if (!buf.u.p)
            FAIL_OUT("invalid data");
        if (buf.type == MP_LIST) {
            const MpList *l = (const MpList *)buf.u.p;

            len = l->len;
            items = l->items;
        } else {
            const MpTuple *t = (const MpTuple *)buf.u.p;

            len = t->len;
            items = &t->items[0];
        }

        for (i = 0; i < len; i++) {
            const MpValue *item = &items[i];

            if ((item->type != MP_INT && item->type != MP_BOOL) ||
                (uint32_t)item->u.i > 255u)
                FAIL_OUT("invalid byte value");
            chunk[clen++] = (uint8_t)item->u.i;
            if (clen == sizeof(chunk)) {
                mp_hal_uart_write(uart_id, chunk, clen);
                clen = 0;
            }
        }
        if (clen)
            mp_hal_uart_write(uart_id, chunk, clen);
        res = mp_int((mp_int_t)len);
        goto out;
    }

    FAIL_OUT("expected str or list of ints");
out:
    return res;
}

static MpValue uart_any(const MpCall *call)
{
    MpInstance *inst = get_self(call, MP_CLS_UART);

    if (!inst)
        return mp_none();
    return mp_int((mp_int_t)mp_hal_uart_any((uint8_t)inst->a));
}

static MpValue uart_read(const MpCall *call)
{
    MpInstance *inst = get_self(call, MP_CLS_UART);
    mp_int_t limit = 1;
    MpValue res;
    uint8_t b;

    if (!inst) return mp_none();
    if (call->nargs && call->args[0].type == MP_NONE) {
        limit = 65535L;
    } else if (call->nargs && (arg0_int(call, &limit) < 0 || limit < 0)) {
        return fail("invalid length");
    }
    /* On the MCU any() only reports one prefetched byte. Poll until the
     * receiver is empty or the requested count has been consumed. */
    res = mp_list_new(0);
    if (res.type != MP_LIST) return mp_none();
    while (limit > 0 && mp_hal_uart_read_byte((uint8_t)inst->a, &b)) {
        MpValue item = mp_int(b);
        limit--;
        if (mp_list_append(res, item) != 0) {
            mp_release(res);
            return fail(msg_out_of_memory);
        }
    }
    return res;
}

static const MpModule mp_module_uart =
    MP_STATIC_MODULE("UART", NULL, 0, uart_ctor);

/* ------------------------------------------------------------------------- */
/* Byte buffer helpers (str or list/tuple of ints)                           */
/* ------------------------------------------------------------------------- */
static int val_len(MpValue v, uint16_t *n)
{
    if (v.type == MP_STR && v.u.p) {
        *n = ((const MpStr *)v.u.p)->len;
        return 1;
    }
    if ((v.type == MP_LIST || v.type == MP_TUPLE) && v.u.p) {
        *n = (v.type == MP_LIST) ? ((const MpList *)v.u.p)->len
                                 : ((const MpTuple *)v.u.p)->len;
        return 1;
    }
    return 0;
}

static int val_byte(MpValue v, uint16_t i, uint8_t *b)
{
    if (v.type == MP_STR) {
        *b = (uint8_t)((const MpStr *)v.u.p)->buf[i];
        return 1;
    }
    {
        const MpValue *it = (v.type == MP_LIST)
            ? &((const MpList *)v.u.p)->items[i]
            : &((const MpTuple *)v.u.p)->items[i];
        if ((it->type != MP_INT && it->type != MP_BOOL) || (uint32_t)it->u.i > 255u)
            return 0;
        *b = (uint8_t)it->u.i;
        return 1;
    }
}

static MpValue bytes_list(const uint8_t *b, uint16_t n)
{
    MpValue r = mp_list_new(n ? n : 1u);
    MpList *l;
    uint16_t i;
    if (r.type != MP_LIST || !r.u.p) {
        mp_error_set(msg_out_of_memory);
        return mp_none();
    }
    l = (MpList *)r.u.p;
    for (i = 0; i < n; i++) l->items[i] = mp_int((mp_int_t)b[i]);
    l->len = n;
    return r;
}

/* ------------------------------------------------------------------------- */
/* SPI (hardware SPI1 / SPI2)                                                */
/* ------------------------------------------------------------------------- */
static MpValue spi_ctor(const MpCall *c)
{
    mp_int_t id = 1, baud = 1000000, mode = 0;
    uint16_t sck, mosi, miso;
    MpValue o;

    (void)int_arg(c, 0, "id", &id);
    if (id == 1) {
        sck = 13; mosi = 11; miso = 12;   /* P1.5 / P1.3 / P1.4 */
    } else if (id == 2) {
        sck = 67; mosi = 65; miso = 66;   /* P8.3 / P8.1 / P8.2 */
    } else {
        return fail("only SPI(1) and SPI(2) supported");
    }
    if (int_arg(c, 1, "baudrate", &baud) < 0 || baud <= 0) return fail("invalid baudrate");
    if (int_arg(c, 2, "mode", &mode) < 0 || mode < 0 || mode > 3) return fail("invalid mode");
    if (!mp_hal_spi_init((uint8_t)id, (uint32_t)baud, (uint8_t)mode, sck, mosi, miso))
        return fail("SPI init failed");
    o = new_inst(MP_CLS_SPI, (uint16_t)id);
    if (o.type == MP_INSTANCE) ((MpInstance *)o.u.p)->b = baud;
    return o;
}

static MpValue spi_write(const MpCall *c)
{
    MpInstance *in = get_self(c, MP_CLS_SPI);
    uint16_t n, i;
    uint8_t b;

    if (!in) return mp_none();
    if (!c->nargs || !val_len(c->args[0], &n))
        return fail("expected str or list of ints");
    for (i = 0; i < n; i++) {
        if (!val_byte(c->args[0], i, &b)) return fail("invalid byte value");
        if (!mp_hal_spi_transfer((uint8_t)in->a, &b, NULL, 1))
            return fail("SPI transfer failed");
    }
    return mp_int((mp_int_t)n);
}

static MpValue spi_read(const MpCall *c)
{
    MpInstance *in = get_self(c, MP_CLS_SPI);
    mp_int_t n;
    uint8_t *buf;
    MpValue r;

    if (!in) return mp_none();
    if (arg0_int(c, &n) <= 0 || n < 0 || n > 4096) return fail("invalid length");
    if (n == 0) return mp_list_new(1u);
    buf = (uint8_t *)mp_alloc((uint32_t)n);
    if (!buf) return fail(msg_out_of_memory);
    if (!mp_hal_spi_transfer((uint8_t)in->a, NULL, buf, (uint16_t)n)) {
        mp_free(buf);
        return fail("SPI transfer failed");
    }
    r = bytes_list(buf, (uint16_t)n);
    mp_free(buf);
    return r;
}

static const MpModule mp_module_spi =
    MP_STATIC_MODULE("SPI", NULL, 0, spi_ctor);

/* ------------------------------------------------------------------------- */
/* I2C (hardware I2C1)                                                       */
/* ------------------------------------------------------------------------- */
static MpValue i2c_ctor(const MpCall *c)
{
    mp_int_t id = 1, freq = 100000;
    uint16_t scl = 13, sda = 12;

    (void)int_arg(c, 0, "id", &id);
    if (id != 1) return fail("only I2C(1) supported");
    if (int_arg(c, 1, "freq", &freq) < 0 || freq <= 0) return fail("invalid I2C freq");
    (void)scl; (void)sda;
    if (!mp_hal_i2c_init(1, (uint32_t)freq, 13, 12)) return fail("I2C init failed");
    return new_inst(MP_CLS_I2C, 1u);
}

static MpValue i2c_scan(const MpCall *c)
{
    MpInstance *in = get_self(c, MP_CLS_I2C);
    MpValue r, iv;
    uint16_t a;
    if (!in) return mp_none();
    r = mp_list_new(8u);
    if (r.type != MP_LIST || !r.u.p) return fail(msg_out_of_memory);
    for (a = 0x08; a <= 0x77; a++) {
        if (mp_hal_i2c_transfer(1, (uint8_t)a, NULL, 0, NULL, 0)) {
            iv = mp_int((mp_int_t)a);
            mp_list_append(r, iv);
        }
    }
    return r;
}

static MpValue i2c_writeto(const MpCall *c)
{
    MpInstance *in = get_self(c, MP_CLS_I2C);
    mp_int_t a;
    uint16_t n, i;
    uint8_t *buf;
    MpValue v;

    if (!in) return mp_none();
    if (c->nargs < 2 || !mp_to_int(c->args[0], &a) || a < 0 || a > 0x7F)
        return fail("invalid I2C arguments");
    v = c->args[1];
    if (!val_len(v, &n)) return fail("expected str or list of ints");
    buf = (uint8_t *)mp_alloc((uint32_t)n + 1u);
    if (!buf) return fail(msg_out_of_memory);
    for (i = 0; i < n; i++) {
        if (!val_byte(v, i, &buf[i])) {
            mp_free(buf);
            return fail("invalid byte value");
        }
    }
    if (!mp_hal_i2c_transfer(1, (uint8_t)a, buf, n, NULL, 0)) {
        mp_free(buf);
        return fail("I2C NACK");
    }
    mp_free(buf);
    return mp_int((mp_int_t)n);
}

static MpValue i2c_readfrom(const MpCall *c)
{
    MpInstance *in = get_self(c, MP_CLS_I2C);
    mp_int_t a, n;
    uint8_t *buf;
    MpValue r;

    if (!in) return mp_none();
    if (c->nargs < 2 || !mp_to_int(c->args[0], &a) || a < 0 || a > 0x7F ||
        !mp_to_int(c->args[1], &n) || n < 0 || n > 4096)
        return fail("invalid I2C arguments");
    buf = (uint8_t *)mp_alloc((uint32_t)(n ? n : 1));
    if (!buf) return fail(msg_out_of_memory);
    if (!mp_hal_i2c_transfer(1, (uint8_t)a, NULL, 0, buf, (uint16_t)n)) {
        mp_free(buf);
        return fail("I2C NACK");
    }
    r = bytes_list(buf, (uint16_t)n);
    mp_free(buf);
    return r;
}

static const MpModule mp_module_i2c =
    MP_STATIC_MODULE("I2C", NULL, 0, i2c_ctor);

/* ------------------------------------------------------------------------- */
/* Timer                                                                     */
/* ------------------------------------------------------------------------- */
static MpValue g_tcb[2];
static uint8_t timer_dispatching;

static MpValue timer_ctor(const MpCall *c)
{
    mp_int_t id, period = 100;
    int r;
    uint8_t tslot;
    MpValue cb = mp_none(), o;
    MpInstance *in;

    r = int_arg(c, 0, "id", &id);
    if (r <= 0 || id < 9 || id > 10) return fail("invalid timer id");
    tslot = (uint8_t)(id - 9);
    r = int_arg(c, 1, "period", &period);
    if (r == 0) r = kw_int(c, "period_ms", &period);
    if (r < 0 || period < 1 || period > 2000) return fail("invalid timer period");
    if (arg_get(c, 2, "callback", &cb) && cb.type != MP_NONE &&
        cb.type != MP_FUNC && cb.type != MP_NATIVE && cb.type != MP_METHOD)
        return fail("callback is not callable");
    o = new_inst(MP_CLS_TIMER, (uint16_t)id);
    if (o.type != MP_INSTANCE) return o;
    if (!mp_hal_timer_start(tslot, (uint32_t)period)) {
        mp_release(o);
        mp_release(g_tcb[tslot]);
        g_tcb[tslot] = mp_none();
        return fail("timer start failed");
    }
    in = (MpInstance *)o.u.p;
    in->b = period;
    in->c = tslot;
    cb = mp_retain(cb);
    mp_release(g_tcb[tslot]);
    g_tcb[tslot] = cb;
    return o;
}

static MpValue timer_deinit(const MpCall *c)
{
    MpInstance *in = get_self(c, MP_CLS_TIMER);
    if (!in) return mp_none();
    mp_hal_timer_stop((uint8_t)in->c);
    mp_release(g_tcb[in->c]);
    g_tcb[in->c] = mp_none();
    return mp_none();
}

static const MpModule mp_module_timer =
    MP_STATIC_MODULE("Timer", NULL, 0, timer_ctor);

void mp_machine_poll_timers(void) MP_REENTRANT
{
    uint8_t m, i;
    /* A Python callback also reaches statement boundaries. Leave new ticks
     * pending until control returns to the interrupted program. */
    if (timer_dispatching) return;
    m = mp_hal_timer_take_pending();
    if (!m) return;
    timer_dispatching = 1u;
    for (i = 0; i < 2u && !mp_error; i++) {
        if ((m & (uint8_t)(1u << i)) && g_tcb[i].type != MP_NONE) {
            MpValue o;
            MpValue cb = mp_retain(g_tcb[i]);
            mp_call_value(cb, &o);
            mp_release(cb);
            mp_release(o);
        }
    }
    timer_dispatching = 0u;
}

void mp_machine_soft_reset(void)
{
    uint8_t i;
    for (i = 0; i < 2u; i++) {
        mp_hal_timer_stop(i);
        mp_release(g_tcb[i]);
        g_tcb[i] = mp_none();
    }
}

/* ------------------------------------------------------------------------- */
/* machine top level                                                         */
/* ------------------------------------------------------------------------- */
static MpValue machine_reset(const MpCall *call)
{
    (void)call;
    mp_hal_reset();
    return mp_none();
}

static const MpModuleAttr machine_attrs[] = {
    MP_ENT_MODULE_("Pin",   &mp_module_pin),
    MP_ENT_MODULE_("ADC",   &mp_module_adc),
    MP_ENT_MODULE_("PWM",   &mp_module_pwm),
    MP_ENT_MODULE_("UART",  &mp_module_uart),
    MP_ENT_MODULE_("SPI",   &mp_module_spi),
    MP_ENT_MODULE_("I2C",   &mp_module_i2c),
    MP_ENT_MODULE_("Timer", &mp_module_timer),
};

static const MpModuleEnt machine_ents[] = {
    MP_ENT_NATIVE_("reset", machine_reset),
};

const MpModule mp_module_machine =
    MP_MODULE_WITH_ATTRS("machine", machine_ents, ARR_LEN(machine_ents), machine_attrs, NULL);

/* ------------------------------------------------------------------------- */
/* Method lookup                                                             */
/* ------------------------------------------------------------------------- */
typedef struct {
    const char *name;
    MpNativeFn  fn;
    uint8_t     cls;
} MpMethodEnt;

static const MpMethodEnt machine_methods[] = {
    {"value",     pin_value,     MP_CLS_PIN},
    {"on",        pin_on,        MP_CLS_PIN},
    {"off",       pin_off,       MP_CLS_PIN},
    {"toggle",    pin_toggle,    MP_CLS_PIN},
    {"read_u16",  adc_read_u16,  MP_CLS_ADC},
    {"read",      adc_read,      MP_CLS_ADC},
    {"freq",      pwm_freq,      MP_CLS_PWM},
    {"duty_u16",  pwm_duty_u16,  MP_CLS_PWM},
    {"duty",      pwm_duty_u16,  MP_CLS_PWM},
    {"deinit",    pwm_deinit,    MP_CLS_PWM},
    {"write",     uart_write,    MP_CLS_UART},
    {"any",       uart_any,      MP_CLS_UART},
    {"read",      uart_read,     MP_CLS_UART},
    {"write",     spi_write,     MP_CLS_SPI},
    {"read",      spi_read,      MP_CLS_SPI},
    {"scan",      i2c_scan,      MP_CLS_I2C},
    {"writeto",   i2c_writeto,   MP_CLS_I2C},
    {"readfrom",  i2c_readfrom,  MP_CLS_I2C},
    {"deinit",    timer_deinit,  MP_CLS_TIMER},
};

MpNativeFn mp_machine_method_lookup(uint8_t cls, const char *name)
{
    uint16_t i;

    if (!name)
        return NULL;
    for (i = 0; i < ARR_LEN(machine_methods); i++) {
        if (machine_methods[i].cls == cls &&
            str_eq(machine_methods[i].name, name))
            return machine_methods[i].fn;
    }
    return NULL;
}
