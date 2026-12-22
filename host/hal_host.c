/*
 * Host (PC) simulator for the STC32G firmware HAL.
 */
#define _POSIX_C_SOURCE 200809L

#include "hal_host.h"
#include "mp_hal.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#if defined(_WIN32)
#include <windows.h>
#include <conio.h>
#include <io.h>
#else
#include <poll.h>
#include <unistd.h>
#endif

#define HOST_MAX_PINS    96
#define HOST_OUT_CAP     65536u   /* including trailing NUL */
#define HOST_IN_CAP      16384u
#define HOST_UART_COUNT  8u
#define HOST_UART_RX_CAP 512u
#define HOST_UART_TX_CAP 1024u    /* including trailing NUL */

typedef struct HostPin {
    uint8_t out_level;
    uint8_t in_level;
    uint8_t mode;
    uint8_t pull;
    uint8_t inited;
} HostPin;

typedef struct HostPwm {
    uint32_t freq;
    uint16_t duty;
    uint8_t  inited;
} HostPwm;

typedef struct HostSim {
    uint32_t tick_ms;
    int      realtime;
    int      capture;
    int      reset_count;

    HostPin  gpio[HOST_MAX_PINS];
    uint16_t adc[HOST_MAX_PINS];
    HostPwm  pwm[HOST_MAX_PINS];

    uint8_t  uart_inited[HOST_UART_COUNT];
    uint8_t  uart_rx[HOST_UART_COUNT][HOST_UART_RX_CAP];
    uint16_t uart_rx_head[HOST_UART_COUNT];
    uint16_t uart_rx_tail[HOST_UART_COUNT];
    uint16_t uart_rx_count[HOST_UART_COUNT];
    char     uart_tx[HOST_UART_COUNT][HOST_UART_TX_CAP];
    uint16_t uart_tx_len[HOST_UART_COUNT];

    uint8_t  in_buf[HOST_IN_CAP];
    uint32_t in_head;
    uint32_t in_tail;
    uint32_t in_count;

    char     out_buf[HOST_OUT_CAP];
    uint32_t out_len;
} HostSim;

/* Defaults: capture enabled. Everything else zero. */
static HostSim sim = { .capture = 1 };
static uint8_t sim_out_last_cr;

/* Hardware SPI (ids 1..3) */
typedef struct HostSpi {
    uint8_t  inited;
    uint8_t  mode;
    uint32_t freq;
    uint16_t sck, mosi, miso;
} HostSpi;
static HostSpi host_spi[3];

/* Hardware I2C (ids 1..2) */
static uint8_t host_i2c_inited[2];

/* Timers: slots 0..4 -> TIM9/10/11/17/18 */
static struct {
    uint8_t  active;
    uint32_t period_ms;
    uint32_t next_ms;
} host_timers[5];

/* W25Q64 SPI flash emulator (commands 0x9F/0x06/0x05/0x03/0x02/0x20). */
#define HOST_W25_SIZE (8u * 1024u * 1024u)
static uint8_t w25_mem[HOST_W25_SIZE];
static uint8_t w25_need_blank = 1;
static struct {
    uint8_t  active;
    uint8_t  cmd;
    uint8_t  phase;
    uint8_t  addr_bytes;
    uint8_t  id_idx;
    uint8_t  wel;
    uint32_t addr;
} w25;
enum {
    W25_PH_CMD = 0, W25_PH_ADDR_READ, W25_PH_ADDR_PP, W25_PH_ADDR_ERASE,
    W25_PH_READ, W25_PH_PP, W25_PH_ID, W25_PH_STATUS, W25_PH_IGNORE
};

static void host_w25_blank(void)
{
    if (w25_need_blank) {
        memset(w25_mem, 0xFF, sizeof(w25_mem));
        w25_need_blank = 0;
    }
}

#if (MP_FS_BACKEND == MP_FS_INTERNAL)
/* Internal EEPROM/flash emulator (erased = 0xFF, writes can only clear bits). */
#define HOST_NVM_SIZE ((uint32_t)MP_INTERNAL_FLASH_SECTORS * MP_NVM_SECTOR_SIZE)
static uint8_t host_nvm[HOST_NVM_SIZE];
static uint8_t host_nvm_need_blank = 1;

static void host_nvm_blank(void)
{
    if (host_nvm_need_blank) {
        memset(host_nvm, 0xFF, sizeof(host_nvm));
        host_nvm_need_blank = 0;
    }
}
#endif

static void host_w25_cs_low(void)
{
    w25.active = 1;
    w25.cmd = 0;
    w25.phase = W25_PH_CMD;
    w25.addr = 0;
    w25.addr_bytes = 0;
    w25.id_idx = 0;
}

static void host_w25_cs_high(void)
{
    if (w25.active && (w25.cmd == 0x02 || w25.cmd == 0x20)) {
        w25.wel = 0;
    }
    w25.active = 0;
    w25.phase = W25_PH_CMD;
}

static uint8_t host_w25_xfer(uint8_t in)
{
    uint8_t out = 0xFF;
    host_w25_blank();
    switch (w25.phase) {
    case W25_PH_CMD:
        w25.cmd = in;
        w25.addr = 0;
        w25.addr_bytes = 0;
        w25.id_idx = 0;
        if (in == 0x9F) w25.phase = W25_PH_ID;
        else if (in == 0x06) { w25.wel = 1; w25.phase = W25_PH_IGNORE; }
        else if (in == 0x05) w25.phase = W25_PH_STATUS;
        else if (in == 0x03) w25.phase = W25_PH_ADDR_READ;
        else if (in == 0x02) w25.phase = W25_PH_ADDR_PP;
        else if (in == 0x20) w25.phase = W25_PH_ADDR_ERASE;
        else w25.phase = W25_PH_IGNORE;
        break;
    case W25_PH_ID:
        if (w25.id_idx == 0) out = 0xEF;
        else if (w25.id_idx == 1) out = 0x40;
        else if (w25.id_idx == 2) out = 0x17;
        if (w25.id_idx < 3) w25.id_idx++;
        break;
    case W25_PH_STATUS:
        out = w25.wel ? 0x02 : 0x00;
        break;
    case W25_PH_ADDR_READ:
    case W25_PH_ADDR_PP:
    case W25_PH_ADDR_ERASE:
        w25.addr = ((w25.addr << 8) | in) & 0xFFFFFFu;
        w25.addr_bytes++;
        if (w25.addr_bytes == 3) {
            if (w25.phase == W25_PH_ADDR_READ) {
                w25.phase = W25_PH_READ;
            } else if (w25.phase == W25_PH_ADDR_PP) {
                w25.phase = W25_PH_PP;
            } else {
                uint32_t base = w25.addr & ~0xFFFu;
                if (base < HOST_W25_SIZE) {
                    memset(w25_mem + base, 0xFF, 4096u);
                }
                w25.phase = W25_PH_IGNORE;
            }
        }
        break;
    case W25_PH_READ:
        out = w25_mem[w25.addr & (HOST_W25_SIZE - 1u)];
        w25.addr++;
        break;
    case W25_PH_PP:
        if (w25.addr < HOST_W25_SIZE) {
            w25_mem[w25.addr] &= in;
        }
        w25.addr++;
        out = 0xFF;
        break;
    default:
        out = 0xFF;
        break;
    }
    return out;
}

/* ------------------------------------------------------------------------- */
/* Internal helpers                                                          */
/* ------------------------------------------------------------------------- */

static int pin_valid(uint16_t pin)
{
    return pin < HOST_MAX_PINS;
}

static int uart_valid(uint8_t id)
{
    return id >= 1u && id <= HOST_UART_COUNT;
}

static HostPin *pin_ptr(uint16_t pin)
{
    return pin_valid(pin) ? &sim.gpio[pin] : NULL;
}

static void os_sleep_ns(uint64_t ns)
{
#if defined(_WIN32)
    Sleep((DWORD)((ns + 999999ull) / 1000000ull));
#else
    struct timespec req;
    req.tv_sec = (time_t)(ns / 1000000000ull);
    req.tv_nsec = (long)(ns % 1000000000ull);
    while (nanosleep(&req, &req) == -1 && errno == EINTR) {
        /* retry with remaining time */
    }
#endif
}

/* ------------------------------------------------------------------------- */
/* HAL implementation                                                        */
/* ------------------------------------------------------------------------- */

void mp_hal_init(void)
{
    memset(sim.gpio, 0, sizeof(sim.gpio));
    for (int i = 0; i < HOST_MAX_PINS; i++) {
        sim.adc[i] = 2048u;
    }
    memset(sim.pwm, 0, sizeof(sim.pwm));

    memset(sim.uart_inited, 0, sizeof(sim.uart_inited));
    memset(sim.uart_rx, 0, sizeof(sim.uart_rx));
    memset(sim.uart_rx_head, 0, sizeof(sim.uart_rx_head));
    memset(sim.uart_rx_tail, 0, sizeof(sim.uart_rx_tail));
    memset(sim.uart_rx_count, 0, sizeof(sim.uart_rx_count));
    memset(sim.uart_tx, 0, sizeof(sim.uart_tx));
    memset(sim.uart_tx_len, 0, sizeof(sim.uart_tx_len));

    sim.tick_ms = 0;
    sim_out_last_cr = 0;
    memset(host_spi, 0, sizeof(host_spi));
    memset(host_i2c_inited, 0, sizeof(host_i2c_inited));
    memset(host_timers, 0, sizeof(host_timers));
    w25.active = 0;
    w25.phase = W25_PH_CMD;
    w25.cmd = 0;
    w25.wel = 0;
    w25_need_blank = 1;
#if (MP_FS_BACKEND == MP_FS_INTERNAL)
    host_nvm_need_blank = 1;
#endif

    /* Preserve console input/output buffers, capture, realtime and the
     * reset counter so tests can inject input before mp_init(). */
}

static void host_out_putc(char c)
{
    fputc(c, stdout);
    if (sim.capture) {
        if (sim.out_len + 1u < HOST_OUT_CAP) {
            sim.out_buf[sim.out_len++] = c;
            sim.out_buf[sim.out_len] = '\0';
        }
    }
}

void mp_hal_write(const char *buf, uint16_t len)
{
    uint16_t i;

    if (!buf || len == 0) {
        return;
    }

    /* Cook newlines like MicroPython's console backend: a lone '\n' is
     * expanded to "\r\n" so serial terminals do not stair-step. */
    for (i = 0; i < len; i++) {
        char c = buf[i];
        if (c == '\n' && !sim_out_last_cr) {
            host_out_putc('\r');
        }
        host_out_putc(c);
        sim_out_last_cr = (c == '\r') ? 1u : 0u;
    }
    fflush(stdout);
}

int mp_hal_read_byte(void)
{
    if (sim.in_count > 0) {
        uint8_t c = sim.in_buf[sim.in_tail];
        sim.in_tail = (sim.in_tail + 1u) % HOST_IN_CAP;
        sim.in_count--;
        return (int)c;
    }

    if (sim.realtime) {
#if defined(_WIN32)
        /* _getch() bypasses stdin when the REPL is driven through a pipe. */
        return _isatty(_fileno(stdin)) ? _getch() : getchar();
#else
        unsigned char c;
        ssize_t r;
        do {
            r = read(STDIN_FILENO, &c, 1);
        } while (r < 0 && errno == EINTR);
        if (r == 1) {
            return (int)c;
        }
        return -1;
#endif
    }

#if defined(_WIN32)
    if (_kbhit()) {
        return _getch();
    }
    return -1;
#else
    {
        struct pollfd pfd;
        pfd.fd = STDIN_FILENO;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int pr = poll(&pfd, 1, 0);
        if (pr <= 0) {
            return -1;
        }
        unsigned char c;
        ssize_t r = read(STDIN_FILENO, &c, 1);
        if (r == 1) {
            return (int)c;
        }
        return -1;
    }
#endif
}

uint32_t mp_hal_ticks_ms(void)
{
    return sim.tick_ms;
}

uint32_t mp_hal_ticks_us(void)
{
    return sim.tick_ms * 1000u;
}

void mp_hal_sleep_ms(uint32_t ms)
{
    if (sim.realtime && ms > 0) {
        os_sleep_ns((uint64_t)ms * 1000000ull);
    }
    sim.tick_ms += ms;
}

void mp_hal_sleep_us(uint32_t us)
{
    if (sim.realtime && us > 0) {
        os_sleep_ns((uint64_t)us * 1000ull);
    }
    /* Virtual tick is millisecond-based; round up so a non-zero sleep
     * always advances time. */
    sim.tick_ms += (us + 999u) / 1000u;
}

void mp_hal_reset(void)
{
    sim.reset_count++;
}

void mp_hal_gpio_init(uint16_t pin, uint8_t mode, uint8_t pull, uint8_t level)
{
    HostPin *p = pin_ptr(pin);
    if (!p) {
        return;
    }
    p->mode = mode;
    p->pull = pull;
    p->out_level = level ? 1u : 0u;
    p->inited = 1;
}

void mp_hal_gpio_write(uint16_t pin, uint8_t level)
{
    HostPin *p = pin_ptr(pin);
    if (!p) {
        return;
    }
    p->out_level = level ? 1u : 0u;
    if (pin != 52u) return;  /* W25Qxx /CS is P6.4. */
    if (level) {
        host_w25_cs_high();
    } else {
        host_w25_cs_low();
    }
}

uint8_t mp_hal_gpio_read(uint16_t pin)
{
    HostPin *p = pin_ptr(pin);
    if (!p) {
        return 0;
    }
    if (p->mode == MP_PIN_IN) {
        return p->in_level;
    }
    return p->out_level;
}

void mp_hal_gpio_toggle(uint16_t pin)
{
    HostPin *p = pin_ptr(pin);
    if (!p) {
        return;
    }
    p->out_level = p->out_level ? 0u : 1u;
}

int mp_hal_adc_init(uint16_t pin)
{
    return pin_valid(pin) ? 1 : 0;
}

int mp_hal_adc_read(uint16_t pin, uint16_t *out)
{
    if (!pin_valid(pin) || !out) {
        return 0;
    }
    *out = sim.adc[pin];
    return 1;
}

int mp_hal_pwm_init(uint16_t pin, uint32_t freq, uint16_t duty)
{
    if (!pin_valid(pin)) {
        return 0;
    }
    sim.pwm[pin].freq = freq;
    sim.pwm[pin].duty = duty;
    sim.pwm[pin].inited = 1;
    return 1;
}

void mp_hal_pwm_set_freq(uint16_t pin, uint32_t freq)
{
    if (!pin_valid(pin)) {
        return;
    }
    sim.pwm[pin].freq = freq;
}

void mp_hal_pwm_set_duty(uint16_t pin, uint16_t duty)
{
    if (!pin_valid(pin)) {
        return;
    }
    sim.pwm[pin].duty = duty;
}

void mp_hal_pwm_deinit(uint16_t pin)
{
    if (!pin_valid(pin)) {
        return;
    }
    sim.pwm[pin].inited = 0;
    sim.pwm[pin].freq = 0;
    sim.pwm[pin].duty = 0;
}

int mp_hal_uart_init(uint8_t uart_id, uint32_t baud,
                     uint16_t tx_pin, uint16_t rx_pin)
{
    (void)tx_pin;
    (void)rx_pin;
    if (!uart_valid(uart_id) || baud == 0) {
        return 0;
    }
    sim.uart_inited[uart_id - 1u] = 1;
    return 1;
}

void mp_hal_uart_write(uint8_t uart_id, const uint8_t *buf, uint16_t len)
{
    if (!uart_valid(uart_id) || !buf || len == 0) {
        return;
    }
    uint8_t idx = (uint8_t)(uart_id - 1u);
    uint16_t used = sim.uart_tx_len[idx];
    uint16_t avail = (uint16_t)((HOST_UART_TX_CAP - 1u) - used);
    uint16_t n = len < avail ? len : avail;
    if (n > 0) {
        memcpy(sim.uart_tx[idx] + used, buf, n);
        used = (uint16_t)(used + n);
        sim.uart_tx_len[idx] = used;
    }
    sim.uart_tx[idx][used] = '\0';
}

int mp_hal_uart_read_byte(uint8_t uart_id, uint8_t *out)
{
    if (!out || !uart_valid(uart_id)) {
        return 0;
    }
    uint8_t idx = (uint8_t)(uart_id - 1u);
    if (sim.uart_rx_count[idx] == 0) {
        return 0;
    }
    uint16_t tail = sim.uart_rx_tail[idx];
    *out = sim.uart_rx[idx][tail];
    sim.uart_rx_tail[idx] =
        (uint16_t)((tail + 1u) % (uint16_t)HOST_UART_RX_CAP);
    sim.uart_rx_count[idx]--;
    return 1;
}

uint16_t mp_hal_uart_any(uint8_t uart_id)
{
    if (!uart_valid(uart_id)) {
        return 0;
    }
    return sim.uart_rx_count[uart_id - 1u];
}

#if (MP_FS_BACKEND == MP_FS_INTERNAL)
int mp_hal_nvm_init(void)
{
    host_nvm_blank();
    return 1;
}

int mp_hal_nvm_read(uint32_t addr, uint8_t *buf, uint16_t len)
{
    host_nvm_blank();
    if (!buf || addr + (uint32_t)len > HOST_NVM_SIZE)
        return 0;
    memcpy(buf, host_nvm + addr, len);
    return 1;
}

int mp_hal_nvm_write(uint32_t addr, const uint8_t *buf, uint16_t len)
{
    uint16_t i;
    host_nvm_blank();
    if (!buf || addr + (uint32_t)len > HOST_NVM_SIZE)
        return 0;
    for (i = 0; i < len; i++)
        host_nvm[addr + i] &= buf[i];
    return 1;
}

int mp_hal_nvm_erase_sector(uint32_t addr)
{
    host_nvm_blank();
    addr &= ~((uint32_t)MP_NVM_SECTOR_SIZE - 1u);
    if (addr + MP_NVM_SECTOR_SIZE > HOST_NVM_SIZE)
        return 0;
    memset(host_nvm + addr, 0xFF, MP_NVM_SECTOR_SIZE);
    return 1;
}
#endif

/* ------------------------------------------------------------------------- */
/* Host test / inspection API                                                */
/* ------------------------------------------------------------------------- */

void host_hal_reset(void)
{
    sim.realtime = 0;
    sim.capture = 1;
    sim.reset_count = 0;

    sim.in_head = 0;
    sim.in_tail = 0;
    sim.in_count = 0;
    memset(sim.in_buf, 0, sizeof(sim.in_buf));

    sim.out_len = 0;
    sim.out_buf[0] = '\0';

    mp_hal_init();
}

void host_input_push(const char *s)
{
    if (!s) {
        return;
    }
    host_input_push_bytes((const uint8_t *)s, (uint32_t)strlen(s));
}

void host_input_push_bytes(const uint8_t *buf, uint32_t len)
{
    if (!buf) {
        return;
    }
    for (uint32_t i = 0; i < len; i++) {
        if (sim.in_count >= HOST_IN_CAP) {
            break;
        }
        sim.in_buf[sim.in_head] = buf[i];
        sim.in_head = (sim.in_head + 1u) % HOST_IN_CAP;
        sim.in_count++;
    }
}

const char *host_output(void)
{
    sim.out_buf[sim.out_len] = '\0';
    return sim.out_buf;
}

void host_output_clear(void)
{
    sim.out_len = 0;
    sim.out_buf[0] = '\0';
}

int host_capture_enable(int on)
{
    int prev = sim.capture;
    sim.capture = on ? 1 : 0;
    return prev;
}

void host_set_realtime(int on)
{
    sim.realtime = on ? 1 : 0;
}

void host_tick_advance(uint32_t ms)
{
    sim.tick_ms += ms;
}

int host_gpio_get_state(uint16_t pin)
{
    HostPin *p = pin_ptr(pin);
    if (!p) {
        return 0;
    }
    if (p->mode == MP_PIN_IN) {
        return p->in_level ? 1 : 0;
    }
    return p->out_level ? 1 : 0;
}

void host_gpio_set_input(uint16_t pin, uint8_t level)
{
    HostPin *p = pin_ptr(pin);
    if (!p) {
        return;
    }
    p->in_level = level ? 1u : 0u;
}

void host_adc_set_value(uint16_t pin, uint16_t raw)
{
    if (!pin_valid(pin)) {
        return;
    }
    sim.adc[pin] = (uint16_t)(raw & 0x0FFFu);
}

uint32_t host_pwm_get_freq(uint16_t pin)
{
    if (!pin_valid(pin)) {
        return 0;
    }
    return sim.pwm[pin].freq;
}

uint16_t host_pwm_get_duty(uint16_t pin)
{
    if (!pin_valid(pin)) {
        return 0;
    }
    return sim.pwm[pin].duty;
}

void host_uart_inject(uint8_t id, const uint8_t *data, uint16_t len)
{
    if (!uart_valid(id) || !data) {
        return;
    }
    uint8_t idx = (uint8_t)(id - 1u);
    for (uint16_t i = 0; i < len; i++) {
        if (sim.uart_rx_count[idx] >= HOST_UART_RX_CAP) {
            break;
        }
        sim.uart_rx[idx][sim.uart_rx_head[idx]] = data[i];
        sim.uart_rx_head[idx] =
            (uint16_t)((sim.uart_rx_head[idx] + 1u) % (uint16_t)HOST_UART_RX_CAP);
        sim.uart_rx_count[idx]++;
    }
}

uint16_t host_uart_take(uint8_t id, uint8_t *buf, uint16_t max)
{
    if (!uart_valid(id) || !buf) {
        return 0;
    }
    uint8_t idx = (uint8_t)(id - 1u);
    uint16_t n = 0;
    while (n < max && sim.uart_rx_count[idx] > 0) {
        buf[n++] = sim.uart_rx[idx][sim.uart_rx_tail[idx]];
        sim.uart_rx_tail[idx] =
            (uint16_t)((sim.uart_rx_tail[idx] + 1u) % (uint16_t)HOST_UART_RX_CAP);
        sim.uart_rx_count[idx]--;
    }
    return n;
}

const char *host_uart_tx_data(uint8_t id, uint16_t *len)
{
    if (!uart_valid(id)) {
        if (len) {
            *len = 0;
        }
        return "";
    }
    uint8_t idx = (uint8_t)(id - 1u);
    sim.uart_tx[idx][sim.uart_tx_len[idx]] = '\0';
    if (len) {
        *len = sim.uart_tx_len[idx];
    }
    return sim.uart_tx[idx];
}

void host_uart_tx_clear(uint8_t id)
{
    if (!uart_valid(id)) {
        return;
    }
    uint8_t idx = (uint8_t)(id - 1u);
    sim.uart_tx_len[idx] = 0;
    sim.uart_tx[idx][0] = '\0';
}

int host_reset_count(void)
{
    return sim.reset_count;
}

/* ------------------------------------------------------------------------- */
/* Hardware SPI                                                              */
/* ------------------------------------------------------------------------- */
int mp_hal_spi_init(uint8_t spi_id, uint32_t freq, uint8_t mode,
                    uint16_t sck, uint16_t mosi, uint16_t miso)
{
    if (spi_id < 1u || spi_id > 3u || freq == 0u || mode > 3u ||
        !pin_valid(sck) || !pin_valid(mosi) || !pin_valid(miso)) {
        return 0;
    }
    host_spi[spi_id - 1u].inited = 1;
    host_spi[spi_id - 1u].mode = mode;
    host_spi[spi_id - 1u].freq = freq;
    host_spi[spi_id - 1u].sck = sck;
    host_spi[spi_id - 1u].mosi = mosi;
    host_spi[spi_id - 1u].miso = miso;
    return 1;
}

int mp_hal_spi_transfer(uint8_t spi_id, const uint8_t *tx, uint8_t *rx,
                        uint16_t len)
{
    uint16_t i;
    if (spi_id < 1u || spi_id > 3u || !host_spi[spi_id - 1u].inited) {
        return 0;
    }
    for (i = 0; i < len; i++) {
        uint8_t in = tx ? tx[i] : 0xFFu;
        uint8_t out = (spi_id == 2u && w25.active) ? host_w25_xfer(in) : in;
        if (rx) {
            rx[i] = out;
        }
    }
    return 1;
}

/* ------------------------------------------------------------------------- */
/* Hardware I2C (no slave device is simulated; every address NACKs)          */
/* ------------------------------------------------------------------------- */
int mp_hal_i2c_init(uint8_t i2c_id, uint32_t freq, uint16_t scl, uint16_t sda)
{
    if (i2c_id < 1u || i2c_id > 2u || freq == 0u ||
        !pin_valid(scl) || !pin_valid(sda)) {
        return 0;
    }
    host_i2c_inited[i2c_id - 1u] = 1;
    return 1;
}

int mp_hal_i2c_transfer(uint8_t i2c_id, uint8_t addr7,
                        const uint8_t *tx, uint16_t txlen,
                        uint8_t *rx, uint16_t rxlen)
{
    (void)addr7; (void)tx; (void)txlen; (void)rx; (void)rxlen;
    if (i2c_id < 1u || i2c_id > 2u || !host_i2c_inited[i2c_id - 1u]) {
        return 0;
    }
    return 0; /* NACK: no simulated device */
}

/* ------------------------------------------------------------------------- */
/* Timer callbacks                                                           */
/* ------------------------------------------------------------------------- */
int mp_hal_timer_start(uint8_t slot, uint32_t period_ms)
{
    if (slot > 4u || period_ms == 0u || period_ms > 2000u) {
        return 0;
    }
    host_timers[slot].active = 1;
    host_timers[slot].period_ms = period_ms;
    host_timers[slot].next_ms = sim.tick_ms + period_ms;
    return 1;
}

void mp_hal_timer_stop(uint8_t slot)
{
    if (slot <= 4u) {
        host_timers[slot].active = 0;
    }
}

uint8_t mp_hal_timer_take_pending(void)
{
    uint8_t mask = 0;
    uint8_t i;
    for (i = 0; i < 5u; i++) {
        if (host_timers[i].active &&
            (int32_t)(sim.tick_ms - host_timers[i].next_ms) >= 0) {
            mask |= (uint8_t)(1u << i);
            host_timers[i].next_ms += host_timers[i].period_ms;
            if ((int32_t)(sim.tick_ms - host_timers[i].next_ms) >= 0) {
                host_timers[i].next_ms = sim.tick_ms + host_timers[i].period_ms;
            }
        }
    }
    return mask;
}
