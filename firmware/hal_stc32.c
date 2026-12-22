/*
 * STC32G144K246 MicroPython-compatible firmware
 * Hardware abstraction layer implementation for the real target.
 *
 * Target: SDCC mcs251, large model, 32-bit / Source mode.
 * Library: Seekfree STC32G144K SDCC port (sdcc/port/libraries).
 *
 * Pin encoding (from mp_hal.h):
 *   pin_id = port_index * 8 + bit, 0..95 for P0..P9, PA, PB.
 * The Seekfree gpio_pin_enum uses one 16-value block per port:
 *   IO_P00 = 0x10..0x17, IO_P10 = 0x20..0x27, ..., IO_PB0 = 0xC0..0xC7.
 * Therefore gpio_enum = 0x10 + port * 16 + bit (NOT 0x10 + pin_id).
 */

#include "mp_hal.h"
#include "mpy.h"

#include "stc32g144k246.h"
#include "zf_common_typedef.h"
#if defined(__C251__)
#include "stc251_xfr.h"     /* C251 xfr_* helpers; the SDCC port has its own */
#include "intrins.h"
#ifndef GPO_OPEN_DRAIN
#define GPO_OPEN_DRAIN GPO_OPEN_DTAIN   /* Keil library spelling */
#endif
#endif
#include "zf_common_clock.h"
#include "zf_driver_delay.h"
#include "zf_driver_gpio.h"
#include "zf_driver_adc.h"
#include "zf_driver_pwm.h"
#include "zf_driver_uart.h"
#include "zf_driver_usb_cdc.h"
#include "zf_driver_pit.h"

#define HAL_PIN_COUNT        96u
#define HAL_RX_RING_SIZE     2048u
#define HAL_RX_RING_MASK     (HAL_RX_RING_SIZE - 1u)
#define HAL_PWM_LIB_DUTY_MAX 10000UL   /* zf_driver_pwm.h PWM_DUTY_MAX */

/* ------------------------------------------------------------------------- */
/* State                                                                     */
/* ------------------------------------------------------------------------- */

/* Console RX ring: single producer (USB ISR) / single consumer (main loop). */
static uint8_t xdata hal_rx_ring[HAL_RX_RING_SIZE];
static volatile uint16_t hal_rx_head;
static volatile uint16_t hal_rx_tail;

/* Sliding 8-byte history for the "@STCISP#" bootloader request sequence. */
static uint8_t hal_isp_hist[8];
static uint8_t hal_isp_hist_idx;
static uint8_t hal_isp_hist_count;
static volatile uint8_t hal_bootloader_request;
static uint8_t hal_out_last_cr;

/* 1 ms system tick, incremented by Timer0 PIT callback. */
static volatile uint32_t hal_tick_ms;
static void hal_tick_cb(void);

/* ADC channel init tracking (bit n = channel n initialised), [0]=ADC1, [1]=ADC2. */
static uint16_t hal_adc_inited[2];

/* PWM: selected library channel and last HAL-scale duty per pin. */
static uint8_t  hal_pwm_used[HAL_PIN_COUNT];
static uint16_t hal_pwm_duty[HAL_PIN_COUNT];

/* UART: one-byte prefetch cache so any() does not consume data. */
static uint8_t hal_uart_inited[8];
static uint8_t hal_uart_prefetch_has[8];
static uint8_t hal_uart_prefetch_val[8];

/* ------------------------------------------------------------------------- */
/* Small helpers                                                             */
/* ------------------------------------------------------------------------- */

static uint8_t hal_pin_valid(uint16_t pin)
{
    return (pin < HAL_PIN_COUNT) ? 1u : 0u;
}

static gpio_pin_enum hal_pin_to_gpio(uint16_t pin)
{
    /* port = pin >> 3, bit = pin & 7; gpio enum = 0x10 + port*0x10 + bit */
    return (gpio_pin_enum)(0x10u + (((pin >> 3) & 0x0Fu) << 4) + (pin & 0x07u));
}

/* Seekfree gpio_init() omits the PnIE digital-input enable for GPI_PULL_DOWN
 * (unlike GPI_IMPEDANCE / GPI_PULL_UP).  Enable it explicitly for all input
 * modes so pull-down inputs can read the pin level. */
static void hal_gpio_enable_digital_input(gpio_pin_enum g)
{
    uint8_t pin_bit = (uint8_t)(g & 0x0Fu);
    uint16_t addr;

    if (g < IO_P80)
    {
        addr = (uint16_t)(0xFE30u + (((uint16_t)g >> 4) - 1u));
    }
    else
    {
        addr = (uint16_t)(0xF9E0u + (((uint16_t)g >> 4) - 9u));
    }
    xfr_or8(addr, (uint8_t)(1u << pin_bit));
}

static void hal_enter_bootloader(void)
{
    /* Same reset sequence as the Seekfree debug_interrupr_handler(). */
    hal_bootloader_request = 0;
    EA = 0;
    xfr_write8(XFR_ADDR_CLKSEL, 0);        /* select default system clock */
    USBCON = 0;                            /* clear USB configuration */
    USBCLK &= 0xF0;
    xfr_write8(XFR_ADDR_IRC48MCR, 0);      /* stop 48 MHz IRC */
    xfr_write8(XFR_ADDR_XOSCCR, 0);        /* stop external crystal */
    system_delay_ms(10);                   /* wait for USB bus reset */
    IAP_CONTR = 0x60;                      /* software reset into ISP/bootloader */
    while (1)
    {
    }
}

static void hal_poll_bootloader(void)
{
    if (hal_bootloader_request)
    {
        hal_enter_bootloader();
    }
}

/* ------------------------------------------------------------------------- */
/* Console: USB CDC + XRAM ring buffer                                       */
/* ------------------------------------------------------------------------- */

static uint8_t hal_isp_magic_match(void)
{
    static const uint8_t magic[8] = { '@', 'S', 'T', 'C', 'I', 'S', 'P', '#' };
    uint8_t i;
    uint8_t pos = hal_isp_hist_idx;   /* oldest byte once history is full */

    if (hal_isp_hist_count < 8u)
    {
        return 0u;
    }
    for (i = 0; i < 8u; i++)
    {
        if (hal_isp_hist[(pos + i) & 7u] != magic[i])
        {
            return 0u;
        }
    }
    return 1u;
}

/* USB CDC RX callback; runs in the USB interrupt context.  Keep it short:
 * push bytes into the ring, handle Ctrl-C, and scan for "@STCISP#".  The
 * actual bootloader reset (which delays 10 ms) is deferred to main context. */
/* SDCC needs __reentrant for the USB callback (it may be invoked through a
 * function pointer from the USB ISR); C251/Keil has no such qualifier. */
#if defined(__SDCC)
#define HAL_USB_CALLBACK_ATTR __reentrant
#else
#define HAL_USB_CALLBACK_ATTR
#endif

static void hal_usb_rx_cb(uint8 *buff, uint16 len) HAL_USB_CALLBACK_ATTR
{
    uint16 i;
    uint16 head;
    uint16 tail;
    uint16 next;
    uint8 b;

    if (buff == 0)
    {
        return;
    }

    head = hal_rx_head;
    tail = hal_rx_tail;

    for (i = 0; i < len; i++)
    {
        b = buff[i];

        /* Console ring enqueue (drop newest byte if the ring is full). */
        next = (uint16)((head + 1u) & HAL_RX_RING_MASK);
        if (next != tail)
        {
            hal_rx_ring[head] = b;
            head = next;
        }

        /* Ctrl-C sets the runtime interrupt flag.  The byte is still queued
         * so a REPL protocol state machine can observe it as well. */
        if (b == 0x03u)
        {
            mp_interrupt = 1;
        }

        /* Sliding-window detection of "@STCISP#" across USB packets. */
        hal_isp_hist[hal_isp_hist_idx] = b;
        hal_isp_hist_idx = (uint8_t)((hal_isp_hist_idx + 1u) & 7u);
        if (hal_isp_hist_count < 8u)
        {
            hal_isp_hist_count++;
        }
        if (hal_isp_hist_count >= 8u)
        {
            if (hal_isp_magic_match())
            {
                hal_bootloader_request = 1;
            }
        }
    }

    hal_rx_head = head;
}

void mp_hal_init(void)
{
    uint16_t i;

    EA = 0;

    hal_rx_head = 0;
    hal_rx_tail = 0;
    hal_isp_hist_idx = 0;
    hal_isp_hist_count = 0;
    hal_bootloader_request = 0;
    hal_tick_ms = 0;
    mp_interrupt = 0;
    hal_out_last_cr = 0;

    for (i = 0; i < HAL_PIN_COUNT; i++)
    {
        hal_pwm_used[i] = 0;
        hal_pwm_duty[i] = 0;
    }
    hal_adc_inited[0] = 0;
    hal_adc_inited[1] = 0;
    for (i = 0; i < 8u; i++)
    {
        hal_uart_inited[i] = 0;
        hal_uart_prefetch_has[i] = 0;
        hal_uart_prefetch_val[i] = 0;
    }

    /* Register the RX callback before enabling the USB peripheral so the
     * very first OUT packet after enumeration cannot be missed. */
    usb_cdc_rx_interrupt(hal_usb_rx_cb);
    usb_cdc_init();

    /* 1 ms tick on Timer0 (1T mode).  This mirrors the library's
     * pit_init(TIM0_PIT, system_clock/1000, ...) without linking the
     * assert/debug/fifo modules. */
    {
        uint32_t period = system_clock / 1000UL;
        uint8_t freq_div = (uint8_t)(period >> 16);
        uint16_t period_temp = (uint16_t)(period / (freq_div + 1u));
        uint16_t reload = (uint16_t)(65536u - period_temp);
        AUXR |= 0x80;                 /* Timer0 1T mode */
        xfr_write8(XFR_ADDR_TM0PS, freq_div);
        TMOD &= 0xF0;                 /* Timer0 mode 0 */
        TL0 = (uint8_t)reload;
        TH0 = (uint8_t)(reload >> 8);
        TR0 = 1;
        ET0 = 1;
    }

    EA = 1;
}

void mp_hal_write(const char *buf, uint16_t len)
{
    uint8_t tmp[64];
    uint8_t n = 0;
    uint16_t i;

    if (buf == 0 || len == 0u)
    {
        return;
    }
    hal_poll_bootloader();

    /* Cook lone '\n' to "\r\n" (MicroPython console convention); explicit
     * "\r\n" from the REPL is passed through unchanged. */
    for (i = 0; i < len; i++)
    {
        char c = buf[i];
        if (c == '\n' && !hal_out_last_cr)
        {
            tmp[n++] = '\r';
            if (n == sizeof(tmp))
            {
                usb_cdc_write_buffer((const uint8 *)tmp, n);
                n = 0;
            }
        }
        tmp[n++] = (uint8)c;
        hal_out_last_cr = (c == '\r') ? 1u : 0u;
        if (n == sizeof(tmp))
        {
            usb_cdc_write_buffer((const uint8 *)tmp, n);
            n = 0;
        }
    }
    if (n > 0u)
    {
        usb_cdc_write_buffer((const uint8 *)tmp, n);
    }
}

int mp_hal_read_byte(void)
{
    uint16_t tail;
    uint16_t head;
    uint8_t b;
    uint8_t irq_was_enabled;

    hal_poll_bootloader();

    /* 16-bit index reads/writes are atomic on the 32-bit MCS-251 core;
     * briefly mask interrupts here too so the empty check, data read and
     * tail advance are one consistent operation. */
    irq_was_enabled = (EA != 0) ? 1u : 0u;
    EA = 0;
    tail = hal_rx_tail;
    head = hal_rx_head;
    if (tail == head)
    {
        if (irq_was_enabled)
        {
            EA = 1;
        }
        return -1;
    }
    b = hal_rx_ring[tail];
    hal_rx_tail = (uint16_t)((tail + 1u) & HAL_RX_RING_MASK);
    if (irq_was_enabled)
    {
        EA = 1;
    }
    return (int)b;
}

/* ------------------------------------------------------------------------- */
/* Time / reset                                                              */
/* ------------------------------------------------------------------------- */

static void hal_tick_cb(void)
{
    hal_tick_ms++;
}

/* Called from firmware/isr.c TM0_IRQHandler(). */
void mp_hal_tick_isr(void)
{
    hal_tick_cb();
}

uint32_t mp_hal_ticks_ms(void)
{
    uint8_t irq_was_enabled;
    uint32_t t;

    hal_poll_bootloader();
    irq_was_enabled = (EA != 0) ? 1u : 0u;
    EA = 0;
    t = hal_tick_ms;
    if (irq_was_enabled)
    {
        EA = 1;
    }
    return t;
}

uint32_t mp_hal_ticks_us(void)
{
    /* 1 ms tick resolution; microsecond precision is not available here. */
    return mp_hal_ticks_ms() * 1000UL;
}

void mp_hal_sleep_ms(uint32_t ms)
{
    uint32_t chunk;

    hal_poll_bootloader();
    while (ms > 0u)
    {
        /* Chunk at 1000 ms so ms * (system_clock / 1000) cannot overflow
         * uint32 for large ms values (96 MHz -> 96,000,000 per second). */
        chunk = (ms > 1000UL) ? 1000UL : ms;
        system_delay_ms(chunk);
        ms -= chunk;
        hal_poll_bootloader();
    }
}

void mp_hal_sleep_us(uint32_t us)
{
    uint32_t chunk;

    hal_poll_bootloader();
    while (us > 0u)
    {
        /* Chunk at 1 s to keep us * (system_clock / 1000000) below UINT32_MAX
         * (96 MHz -> 96 ticks/us; 1,000,000 us -> 96,000,000). */
        chunk = (us > 1000000UL) ? 1000000UL : us;
        system_delay_us(chunk);
        us -= chunk;
        hal_poll_bootloader();
    }
}

void mp_hal_reset(void)
{
    EA = 0;
    /* STC32G manual 8.1.2 (IAP_CONTR):
     *   SWBS=0, SWBS2=0, SWRST=1 -> 0x20: reset and run user program area.
     *   0x60 has SWBS=1 and resets into the system ISP/bootloader area, which
     *   with USB attached enters download mode instead of restarting Python.
     * Use the @STCISP# console sequence (hal_enter_bootloader) to enter ISP. */
    IAP_CONTR = 0x20;
    while (1)
    {
    }
}

/* ------------------------------------------------------------------------- */
/* GPIO                                                                      */
/* ------------------------------------------------------------------------- */

void mp_hal_gpio_init(uint16_t pin, uint8_t mode, uint8_t pull, uint8_t level)
{
    gpio_dir_enum dir;
    gpio_mode_enum gmode;

    if (!hal_pin_valid(pin))
    {
        return;
    }

    if (mode == MP_PIN_OUT)
    {
        dir = GPO;
        gmode = GPO_PUSH_PULL;
    }
    else if (mode == MP_PIN_OPEN_DRAIN)
    {
        dir = GPO;
        gmode = GPO_OPEN_DRAIN;
    }
    else
    {
        dir = GPI;
        if (pull == MP_PIN_PULL_UP)
        {
            gmode = GPI_PULL_UP;
        }
        else if (pull == MP_PIN_PULL_DOWN)
        {
            gmode = GPI_PULL_DOWN;
        }
        else
        {
            gmode = GPI_IMPEDANCE;
        }
    }

    {
        gpio_pin_enum g = hal_pin_to_gpio(pin);

        gpio_init(g, dir, (uint8)(level ? 1u : 0u), gmode);
        if (dir == GPI)
        {
            hal_gpio_enable_digital_input(g);
        }
    }
}

void mp_hal_gpio_write(uint16_t pin, uint8_t level)
{
    if (!hal_pin_valid(pin))
    {
        return;
    }
    gpio_set_level(hal_pin_to_gpio(pin), (uint8)(level ? 1u : 0u));
}

uint8_t mp_hal_gpio_read(uint16_t pin)
{
    if (!hal_pin_valid(pin))
    {
        return 0u;
    }
    return gpio_get_level(hal_pin_to_gpio(pin)) ? 1u : 0u;
}

void mp_hal_gpio_toggle(uint16_t pin)
{
    if (!hal_pin_valid(pin))
    {
        return;
    }
    gpio_toggle_level(hal_pin_to_gpio(pin));
}

/* ------------------------------------------------------------------------- */
/* ADC                                                                       */
/* ------------------------------------------------------------------------- */

static int hal_adc_channel_for_pin(uint16_t pin, adc_channel_enum *ch)
{
    switch (pin)
    {
        /* ADC1: P10..P17 -> CH0..CH7 */
        case 8:  *ch = ADC1_CH0_P10;  return 1;
        case 9:  *ch = ADC1_CH1_P11;  return 1;
        case 10: *ch = ADC1_CH2_P12;  return 1;
        case 11: *ch = ADC1_CH3_P13;  return 1;
        case 12: *ch = ADC1_CH4_P14;  return 1;
        case 13: *ch = ADC1_CH5_P15;  return 1;
        case 14: *ch = ADC1_CH6_P16;  return 1;
        case 15: *ch = ADC1_CH7_P17;  return 1;

        /* ADC1: P00..P02 -> CH8..CH10 */
        case 0:  *ch = ADC1_CH8_P00;  return 1;
        case 1:  *ch = ADC1_CH9_P01;  return 1;
        case 2:  *ch = ADC1_CH10_P02; return 1;

        /* ADC2: P03..P07 -> CH3..CH7 */
        case 3:  *ch = ADC2_CH3_P03;  return 1;
        case 4:  *ch = ADC2_CH4_P04;  return 1;
        case 5:  *ch = ADC2_CH5_P05;  return 1;
        case 6:  *ch = ADC2_CH6_P06;  return 1;
        case 7:  *ch = ADC2_CH7_P07;  return 1;

        /* ADC2: P60..P62 -> CH8..CH10 */
        case 48: *ch = ADC2_CH8_P60;  return 1;
        case 49: *ch = ADC2_CH9_P61;  return 1;
        case 50: *ch = ADC2_CH10_P62; return 1;

        default: return 0;
    }
}

static void hal_adc_ensure_init(adc_channel_enum ch)
{
    uint16_t v = (uint16_t)ch;
    uint8_t bank = (uint8_t)((v >> 12) & 0x01u);   /* 0=ADC1, 1=ADC2 */
    uint8_t ch_bit = (uint8_t)((v >> 8) & 0x0Fu);  /* channel 0..10 */
    uint16_t mask = (uint16_t)(1u << ch_bit);

    if ((hal_adc_inited[bank] & mask) == 0u)
    {
        adc_init(ch, ADC_12BIT);
        hal_adc_inited[bank] |= mask;
    }
}

int mp_hal_adc_init(uint16_t pin)
{
    adc_channel_enum ch;

    if (!hal_adc_channel_for_pin(pin, &ch))
    {
        return 0;
    }
    hal_adc_ensure_init(ch);
    return 1;
}

int mp_hal_adc_read(uint16_t pin, uint16_t *out)
{
    adc_channel_enum ch;

    if (out == 0 || !hal_adc_channel_for_pin(pin, &ch))
    {
        return 0;
    }
    hal_adc_ensure_init(ch);
    *out = (uint16_t)adc_convert(ch);
    return 1;
}

/* ------------------------------------------------------------------------- */
/* PWM                                                                       */
/* ------------------------------------------------------------------------- */

/* Generated from zf_driver_pwm.h by tools/gen_pwm_table.py:
 * pwm_pin_table[pin_id] = pwm_channel_enum or 0xFFFF if unsupported. */
#include "pwm_table.inc"

/* HAL duty is 0..65535; the library uses PWM_DUTY_MAX = 10000.
 * Mapping: lib_duty = duty * 10000 / 65535 (floor).  duty = 65535 maps
 * exactly to 10000, which pwm_init()/pwm_set_duty() turn into 100% (ARR+1). */
static uint32_t hal_pwm_duty_to_lib(uint16_t duty)
{
    if (duty == 0u)
    {
        return 0UL;
    }
    if (duty >= 65535u)
    {
        return HAL_PWM_LIB_DUTY_MAX;
    }
    return ((uint32_t)duty * HAL_PWM_LIB_DUTY_MAX) / 65535UL;
}

static uint8_t hal_pwm_freq_valid(uint32_t freq)
{
    if (freq == 0u)
    {
        return 0u;
    }
    /* The library derives a 16-bit period from system_clock / freq; require
     * at least two system clocks per period. */
    if (system_clock == 0u || freq > (system_clock / 2UL))
    {
        return 0u;
    }
    return 1u;
}

int mp_hal_pwm_init(uint16_t pin, uint32_t freq, uint16_t duty)
{
    uint16_t ch;

    if (!hal_pin_valid(pin) || !hal_pwm_freq_valid(freq))
    {
        return 0;
    }
    ch = pwm_pin_table[pin];
    if (ch == 0xFFFFu)
    {
        return 0;
    }

    pwm_init((pwm_channel_enum)ch, freq, hal_pwm_duty_to_lib(duty));
    hal_pwm_used[pin] = 1;
    hal_pwm_duty[pin] = duty;
    return 1;
}

void mp_hal_pwm_set_freq(uint16_t pin, uint32_t freq)
{
    uint16_t ch;

    if (!hal_pin_valid(pin) || !hal_pwm_used[pin] || !hal_pwm_freq_valid(freq))
    {
        return;
    }
    ch = pwm_pin_table[pin];
    /* pwm_set_freq() needs the current duty because it also rewrites ARR/CCR. */
    pwm_set_freq((pwm_channel_enum)ch, freq, hal_pwm_duty_to_lib(hal_pwm_duty[pin]));
}

void mp_hal_pwm_set_duty(uint16_t pin, uint16_t duty)
{
    uint16_t ch;

    if (!hal_pin_valid(pin) || !hal_pwm_used[pin])
    {
        return;
    }
    ch = pwm_pin_table[pin];
    hal_pwm_duty[pin] = duty;
    pwm_set_duty((pwm_channel_enum)ch, hal_pwm_duty_to_lib(duty));
}

void mp_hal_pwm_deinit(uint16_t pin)
{
    uint16_t ch;

    if (!hal_pin_valid(pin) || !hal_pwm_used[pin])
    {
        return;
    }
    ch = pwm_pin_table[pin];
    pwm_set_duty((pwm_channel_enum)ch, 0UL);
    hal_pwm_duty[pin] = 0;
    hal_pwm_used[pin] = 0;
}

/* ------------------------------------------------------------------------- */
/* UART                                                                      */
/* ------------------------------------------------------------------------- */

#define HAL_UART_TX_KEY(id) ((uint8_t)(((id) - 1u) | 0x08u))
#define HAL_UART_RX_KEY(id) ((uint8_t)(((id) - 1u) | 0x00u))

typedef struct
{
    uint8_t  key;    /* (uart_id - 1) | (is_tx ? 0x08 : 0) */
    uint8_t  pin;    /* pin_id = port * 8 + bit */
    uint16_t value;  /* uart_pin_enum */
} hal_uart_pin_entry_t;

/* All unambiguous combinations listed in zf_driver_uart.h.
 * Skipped because the header enum has suspicious/incorrect low bytes:
 *   UART3_RX_PB6 == 0x2300 | IO_P50  (PB6/PB7 UART3 group skipped)
 *   UART4_RX_PC0 == 0x3300 | IO_P52  (PC0/PC1 UART4 group skipped; also PC
 *                                     is outside the 0..95 pin id range)
 * UART2 P84/P85 and PA0/PA1 are listed correctly in the header, but
 * uart_tim_init() tests P46/P47 four times instead of selecting those two
 * groups; mp_hal_uart_init() fixes the P_SW2/P_SWX1 mux bits after uart_init(). */
static const hal_uart_pin_entry_t hal_uart_pins[] =
{
    /* UART1: (P30/P31), (P36/P37), (P16/P17), (P43/P44) */
    { HAL_UART_RX_KEY(1), 24, (uint16_t)UART1_RX_P30 },
    { HAL_UART_TX_KEY(1), 25, (uint16_t)UART1_TX_P31 },
    { HAL_UART_RX_KEY(1), 30, (uint16_t)UART1_RX_P36 },
    { HAL_UART_TX_KEY(1), 31, (uint16_t)UART1_TX_P37 },
    { HAL_UART_RX_KEY(1), 14, (uint16_t)UART1_RX_P16 },
    { HAL_UART_TX_KEY(1), 15, (uint16_t)UART1_TX_P17 },
    { HAL_UART_RX_KEY(1), 35, (uint16_t)UART1_RX_P43 },
    { HAL_UART_TX_KEY(1), 36, (uint16_t)UART1_TX_P44 },

    /* UART2: (P10/P11), (P46/P47), (P84/P85), (PA0/PA1) */
    { HAL_UART_RX_KEY(2), 8,  (uint16_t)UART2_RX_P10 },
    { HAL_UART_TX_KEY(2), 9,  (uint16_t)UART2_TX_P11 },
    { HAL_UART_RX_KEY(2), 38, (uint16_t)UART2_RX_P46 },
    { HAL_UART_TX_KEY(2), 39, (uint16_t)UART2_TX_P47 },
    { HAL_UART_RX_KEY(2), 68, (uint16_t)UART2_RX_P84 },
    { HAL_UART_TX_KEY(2), 69, (uint16_t)UART2_TX_P85 },
    { HAL_UART_RX_KEY(2), 80, (uint16_t)UART2_RX_PA0 },
    { HAL_UART_TX_KEY(2), 81, (uint16_t)UART2_TX_PA1 },

    /* UART3: (P00/P01), (P50/P51), (P86/P87); PB6/PB7 skipped */
    { HAL_UART_RX_KEY(3), 0,  (uint16_t)UART3_RX_P00 },
    { HAL_UART_TX_KEY(3), 1,  (uint16_t)UART3_TX_P01 },
    { HAL_UART_RX_KEY(3), 40, (uint16_t)UART3_RX_P50 },
    { HAL_UART_TX_KEY(3), 41, (uint16_t)UART3_TX_P51 },
    { HAL_UART_RX_KEY(3), 70, (uint16_t)UART3_RX_P86 },
    { HAL_UART_TX_KEY(3), 71, (uint16_t)UART3_TX_P87 },

    /* UART4: (P02/P03), (P52/P53), (PA2/PA3); PC0/PC1 skipped */
    { HAL_UART_RX_KEY(4), 2,  (uint16_t)UART4_RX_P02 },
    { HAL_UART_TX_KEY(4), 3,  (uint16_t)UART4_TX_P03 },
    { HAL_UART_RX_KEY(4), 42, (uint16_t)UART4_RX_P52 },
    { HAL_UART_TX_KEY(4), 43, (uint16_t)UART4_TX_P53 },
    { HAL_UART_RX_KEY(4), 82, (uint16_t)UART4_RX_PA2 },
    { HAL_UART_TX_KEY(4), 83, (uint16_t)UART4_TX_PA3 },

    /* UART5: (P04/P05), (P40/P41), (P14/P15), (P20/P21) */
    { HAL_UART_RX_KEY(5), 4,  (uint16_t)UART5_RX_P04 },
    { HAL_UART_TX_KEY(5), 5,  (uint16_t)UART5_TX_P05 },
    { HAL_UART_RX_KEY(5), 32, (uint16_t)UART5_RX_P40 },
    { HAL_UART_TX_KEY(5), 33, (uint16_t)UART5_TX_P41 },
    { HAL_UART_RX_KEY(5), 12, (uint16_t)UART5_RX_P14 },
    { HAL_UART_TX_KEY(5), 13, (uint16_t)UART5_TX_P15 },
    { HAL_UART_RX_KEY(5), 16, (uint16_t)UART5_RX_P20 },
    { HAL_UART_TX_KEY(5), 17, (uint16_t)UART5_TX_P21 },

    /* UART6: (P06/P07), (P62/P63), (P32/P33), (P26/P27) */
    { HAL_UART_RX_KEY(6), 6,  (uint16_t)UART6_RX_P06 },
    { HAL_UART_TX_KEY(6), 7,  (uint16_t)UART6_TX_P07 },
    { HAL_UART_RX_KEY(6), 50, (uint16_t)UART6_RX_P62 },
    { HAL_UART_TX_KEY(6), 51, (uint16_t)UART6_TX_P63 },
    { HAL_UART_RX_KEY(6), 26, (uint16_t)UART6_RX_P32 },
    { HAL_UART_TX_KEY(6), 27, (uint16_t)UART6_TX_P33 },
    { HAL_UART_RX_KEY(6), 22, (uint16_t)UART6_RX_P26 },
    { HAL_UART_TX_KEY(6), 23, (uint16_t)UART6_TX_P27 },

    /* UART7: (P50/P51), (PA4/PA5), (P90/P91), (P12/P13) */
    { HAL_UART_RX_KEY(7), 40, (uint16_t)UART7_RX_P50 },
    { HAL_UART_TX_KEY(7), 41, (uint16_t)UART7_TX_P51 },
    { HAL_UART_RX_KEY(7), 84, (uint16_t)UART7_RX_PA4 },
    { HAL_UART_TX_KEY(7), 85, (uint16_t)UART7_TX_PA5 },
    { HAL_UART_RX_KEY(7), 72, (uint16_t)UART7_RX_P90 },
    { HAL_UART_TX_KEY(7), 73, (uint16_t)UART7_TX_P91 },
    { HAL_UART_RX_KEY(7), 10, (uint16_t)UART7_RX_P12 },
    { HAL_UART_TX_KEY(7), 11, (uint16_t)UART7_TX_P13 },

    /* UART8: (P52/P53), (PA6/PA7), (P92/P93), (P60/P61) */
    { HAL_UART_RX_KEY(8), 42, (uint16_t)UART8_RX_P52 },
    { HAL_UART_TX_KEY(8), 43, (uint16_t)UART8_TX_P53 },
    { HAL_UART_RX_KEY(8), 86, (uint16_t)UART8_RX_PA6 },
    { HAL_UART_TX_KEY(8), 87, (uint16_t)UART8_TX_PA7 },
    { HAL_UART_RX_KEY(8), 74, (uint16_t)UART8_RX_P92 },
    { HAL_UART_TX_KEY(8), 75, (uint16_t)UART8_TX_P93 },
    { HAL_UART_RX_KEY(8), 48, (uint16_t)UART8_RX_P60 },
    { HAL_UART_TX_KEY(8), 49, (uint16_t)UART8_TX_P61 },
};

/* Default pin ids: UART1 P37/P36, UART2 P11/P10, UART3 P01/P00,
 * UART4 P03/P02, UART5 P05/P04, UART6 P07/P06, UART7 P51/P50, UART8 P53/P52. */
static const uint8_t hal_uart_default_tx[8] = { 31, 9, 1, 3, 5, 7, 41, 43 };
static const uint8_t hal_uart_default_rx[8] = { 30, 8, 0, 2, 4, 6, 40, 42 };

static int hal_uart_lookup(uint8_t uart_id, uint8_t pin, uint8_t is_tx, uint16_t *value)
{
    uint8_t key = (uint8_t)((uart_id - 1u) | (is_tx ? 0x08u : 0x00u));
    uint16_t i;
    uint16_t n = (uint16_t)(sizeof(hal_uart_pins) / sizeof(hal_uart_pins[0]));

    for (i = 0; i < n; i++)
    {
        if (hal_uart_pins[i].key == key && hal_uart_pins[i].pin == pin)
        {
            *value = hal_uart_pins[i].value;
            return 1;
        }
    }
    return 0;
}

int mp_hal_uart_init(uint8_t uart_id, uint32_t baud, uint16_t tx_pin, uint16_t rx_pin)
{
    uint16_t tx_val;
    uint16_t rx_val;
    uint8_t idx;

    if (uart_id < 1u || uart_id > 8u || baud == 0u)
    {
        return 0;
    }
    idx = (uint8_t)(uart_id - 1u);

    if (tx_pin == MP_PIN_NONE)
    {
        tx_pin = hal_uart_default_tx[idx];
    }
    if (rx_pin == MP_PIN_NONE)
    {
        rx_pin = hal_uart_default_rx[idx];
    }
    if (!hal_pin_valid(tx_pin) || !hal_pin_valid(rx_pin))
    {
        return 0;
    }

    if (!hal_uart_lookup(uart_id, (uint8_t)tx_pin, 1u, &tx_val))
    {
        return 0;
    }
    if (!hal_uart_lookup(uart_id, (uint8_t)rx_pin, 0u, &rx_val))
    {
        return 0;
    }
    /* TX and RX must belong to the same pin-mux group. */
    if (((tx_val >> 8) & 0x0Fu) != ((rx_val >> 8) & 0x0Fu))
    {
        return 0;
    }
    /* Sanity check the enum high nibble matches the UART id. */
    if (((tx_val >> 12) & 0x0Fu) != idx || ((rx_val >> 12) & 0x0Fu) != idx)
    {
        return 0;
    }

    uart_init((uart_index_enum)idx, baud, (uart_pin_enum)tx_val, (uart_pin_enum)rx_val);

    /* Work around the library's UART2 pin-mux conditions for P84/P85 and
     * PA0/PA1 (uart_tim_init only compares P46/P47). */
    if (uart_id == 2u &&
        (tx_val == (uint16_t)UART2_TX_P85 || tx_val == (uint16_t)UART2_TX_PA1))
    {
        if (tx_val == (uint16_t)UART2_TX_P85)
        {
            P_SW2 &= (uint8)~0x01u;
        }
        else
        {
            P_SW2 |= 0x01u;
        }
        xfr_and8(XFR_ADDR_P_SWX1, (uint8)~0x20u);
        xfr_or8(XFR_ADDR_P_SWX1, 0x20u);
    }

    hal_uart_inited[idx] = 1;
    hal_uart_prefetch_has[idx] = 0;
    hal_uart_prefetch_val[idx] = 0;
    return 1;
}

void mp_hal_uart_write(uint8_t uart_id, const uint8_t *buf, uint16_t len)
{
    uint8_t idx;

    if (uart_id < 1u || uart_id > 8u || buf == 0 || len == 0u)
    {
        return;
    }
    idx = (uint8_t)(uart_id - 1u);
    if (!hal_uart_inited[idx])
    {
        return;
    }
    uart_write_buffer((uart_index_enum)idx, (const uint8 *)buf, (uint16)len);
}

int mp_hal_uart_read_byte(uint8_t uart_id, uint8_t *out)
{
    uint8_t idx;
    uint8_t dat;

    if (uart_id < 1u || uart_id > 8u || out == 0)
    {
        return 0;
    }
    idx = (uint8_t)(uart_id - 1u);
    if (!hal_uart_inited[idx])
    {
        return 0;
    }

    if (hal_uart_prefetch_has[idx])
    {
        *out = hal_uart_prefetch_val[idx];
        hal_uart_prefetch_has[idx] = 0;
        return 1;
    }

    /* uart_query_byte() returns 1 when a byte was received, 0 if empty; it
     * polls the DMA receive status and restarts the 1-byte DMA reception. */
    dat = 0;
    if (uart_query_byte((uart_index_enum)idx, &dat))
    {
        *out = dat;
        return 1;
    }
    return 0;
}

uint16_t mp_hal_uart_any(uint8_t uart_id)
{
    uint8_t idx;
    uint8_t dat;

    if (uart_id < 1u || uart_id > 8u)
    {
        return 0;
    }
    idx = (uint8_t)(uart_id - 1u);
    if (!hal_uart_inited[idx])
    {
        return 0;
    }

    if (hal_uart_prefetch_has[idx])
    {
        return 1u;
    }

    /* Non-destructive availability check: query once and stash the byte in
     * the 1-byte prefetch tslot; read_byte() will consume it first. */
    dat = 0;
    if (uart_query_byte((uart_index_enum)idx, &dat))
    {
        hal_uart_prefetch_val[idx] = dat;
        hal_uart_prefetch_has[idx] = 1;
        return 1u;
    }
    return 0u;
}

/* ========================================================================= */
/* Internal data flash / EEPROM (IAP)                                        */
/* ========================================================================= */
#if (MP_FS_BACKEND == MP_FS_INTERNAL)
static int nvm_op(uint8_t cmd, uint32_t addr, uint8_t val)
{
    uint8_t irq;

    IAP_CONTR = 0x80u;             /* enable IAP, clear CMD_FAIL */
    IAP_CMD = (uint8_t)(cmd & 0x0Fu);
    IAP_ADDRL = (uint8_t)addr;
    IAP_ADDRH = (uint8_t)(addr >> 8);
    IAP_ADDRE = (uint8_t)(addr >> 16);
    if (cmd == 2u)
        IAP_DATA = val;

    irq = (EA != 0) ? 1u : 0u;
    EA = 0;
    IAP_TRIG = 0x5Au;              /* mandatory trigger sequence: 5A then A5 */
    IAP_TRIG = 0xA5u;
#if defined(__C251__)
    _nop_();
    _nop_();
    _nop_();
    _nop_();
#endif
    if (irq)
        EA = 1;

    if (IAP_CONTR & 0x10u) {       /* CMD_FAIL */
        IAP_CONTR = 0x80u;         /* clear failure status */
        return 0;
    }
    return 1;
}

int mp_hal_nvm_init(void)
{
    uint32_t mhz = system_clock / 1000000UL;
    IAP_CONTR = 0x80u;
    if (mhz == 0u) mhz = 1u;
    if (mhz > 254u) mhz = 254u;
    IAP_TPS = (uint8_t)(mhz + 1u); /* conservative wait time, matches library */
    IAP_CMD = 0;
    return 1;
}

int mp_hal_nvm_read(uint32_t addr, uint8_t *buf, uint16_t len)
{
    uint16_t i;
    if (buf == 0 || addr + (uint32_t)len >
        (uint32_t)MP_INTERNAL_FLASH_SECTORS * MP_NVM_SECTOR_SIZE)
        return 0;
    for (i = 0; i < len; i++) {
        if (!nvm_op(1u, addr + (uint32_t)i, 0u))
            return 0;
        buf[i] = IAP_DATA;
    }
    return 1;
}

int mp_hal_nvm_write(uint32_t addr, const uint8_t *buf, uint16_t len)
{
    uint16_t i;
    if (buf == 0 || addr + (uint32_t)len >
        (uint32_t)MP_INTERNAL_FLASH_SECTORS * MP_NVM_SECTOR_SIZE)
        return 0;
    for (i = 0; i < len; i++) {
        if (!nvm_op(2u, addr + (uint32_t)i, buf[i]))
            return 0;
    }
    return 1;
}

int mp_hal_nvm_erase_sector(uint32_t addr)
{
    addr &= ~((uint32_t)MP_NVM_SECTOR_SIZE - 1u);
    if (addr + MP_NVM_SECTOR_SIZE >
        (uint32_t)MP_INTERNAL_FLASH_SECTORS * MP_NVM_SECTOR_SIZE)
        return 0;
    if (!nvm_op(3u, addr, 0u))
        return 0;
    system_delay_ms(1);            /* erase is ~4-6 ms; CPU already idles */
    return 1;
}
#endif /* MP_FS_INTERNAL */

/* ========================================================================= */
/* Hardware SPI1 / SPI2                                                      */
/* ========================================================================= */
static uint8_t hal_spi1_ok;
static uint8_t hal_spi2_ok;
#define SPI2_BASE   0xF800u   /* SPI2CTL..SPI2_CLKDIV XFR offsets */
#define XFR_P_SWX4  0xFD6Cu   /* P_SWX4: SPI2_S = bits[1:0] */

int mp_hal_spi_init(uint8_t spi_id, uint32_t freq, uint8_t mode,
                    uint16_t sck, uint16_t mosi, uint16_t miso)
{
    uint32_t div;
    uint8_t ctl;

    if (freq == 0u || mode > 3u || system_clock == 0u)
        return 0;
    /* Standard SPI uses CLKDIV (1..255) followed by /4, /8 or /16.
     * Round the divisor up. /2 requires the separate high-speed mode. */
    ctl = (uint8_t)(0xD0u | (mode << 2));
    div = (system_clock - 1UL) / freq / 4UL + 1UL;
    while (div > 255u) {
        if ((ctl & 3u) == 2u) return 0;
        div = (div + 1u) >> 1;
        ctl++;
    }

    if (spi_id == 1u) {
        if (sck != 13u || mosi != 11u || miso != 12u)
            return 0;               /* SPI1_CH1: P1.5/P1.3/P1.4 */
        gpio_init(hal_pin_to_gpio(sck), GPO, 1, GPO_PUSH_PULL);
        gpio_init(hal_pin_to_gpio(mosi), GPO, 1, GPO_PUSH_PULL);
        gpio_init(hal_pin_to_gpio(miso), GPI, 0, GPI_IMPEDANCE);
        P_SW1 &= (uint8_t)~0x0Cu;   /* SPI_S = 00 */
        xfr_write8(XFR_ADDR_SPI_CLKDIV, (uint8_t)div);
        SPCTL = ctl;
        SPSTAT = 0xC0;
        hal_spi1_ok = 1;
        return 1;
    }

    if (spi_id == 2u) {
        if (sck != 67u || mosi != 65u || miso != 66u)
            return 0;               /* SPI2_CH4: P8.3/P8.1/P8.2 */
        gpio_init(hal_pin_to_gpio(sck), GPO, 1, GPO_PUSH_PULL);
        gpio_init(hal_pin_to_gpio(mosi), GPO, 1, GPO_PUSH_PULL);
        gpio_init(hal_pin_to_gpio(miso), GPI, 0, GPI_IMPEDANCE);
        xfr_and8(XFR_P_SWX4, (uint8_t)~0x03u);
        xfr_or8(XFR_P_SWX4, 0x03u); /* SPI2_S = 11 (P8.3/P8.1/P8.2/P8.0) */
        xfr_write8(SPI2_BASE + 8u, (uint8_t)div);
        xfr_write8(SPI2_BASE + 0u, ctl);
        xfr_write8(SPI2_BASE + 1u, 0xC0u);
        hal_spi2_ok = 1;
        return 1;
    }

    return 0;
}

int mp_hal_spi_transfer(uint8_t spi_id, const uint8_t *tx, uint8_t *rx,
                        uint16_t len)
{
    uint16_t i;

    if (spi_id == 1u && hal_spi1_ok) {
        for (i = 0; i < len; i++) {
            uint8_t in = tx ? tx[i] : 0xFFu;
            SPSTAT = 0xC0;
            SPDAT = in;
            while (!(SPSTAT & 0x80u)) {}
            if (rx)
                rx[i] = SPDAT;
        }
        return 1;
    }

    if (spi_id == 2u && hal_spi2_ok) {
        for (i = 0; i < len; i++) {
            uint8_t in = tx ? tx[i] : 0xFFu;
            xfr_write8(SPI2_BASE + 1u, 0xC0u);
            xfr_write8(SPI2_BASE + 2u, in);
            while (!(xfr_read8(SPI2_BASE + 1u) & 0x80u)) {}
            if (rx)
                rx[i] = xfr_read8(SPI2_BASE + 2u);
        }
        return 1;
    }

    return 0;
}

/* ========================================================================= */
/* Hardware I2C1 master                                                      */
/* ========================================================================= */
static uint8_t hal_i2c_ok;
#define I2C_BASE 0xFE80u

int mp_hal_i2c_init(uint8_t i2c_id, uint32_t freq, uint16_t scl, uint16_t sda)
{
    uint32_t q, speed;
    if (i2c_id != 1u || freq == 0u || scl != 13u || sda != 12u)
        return 0;
    P_SW2 &= (uint8_t)~0x30u;
    gpio_init(hal_pin_to_gpio(scl), GPO, 1, GPO_OPEN_DRAIN);
    gpio_init(hal_pin_to_gpio(sda), GPO, 1, GPO_OPEN_DRAIN);
    q = system_clock / freq;
    if (q < 8u) q = 8u;
    speed = (q - 8u) / 4u;
    if (speed > 0x3FFFu) speed = 0x3FFFu;
    xfr_write8(I2C_BASE + 0u, (uint8_t)(0xC0u | (speed & 0x3Fu)));
    xfr_write8(I2C_BASE + 9u, (uint8_t)(speed >> 6));
    xfr_write8(I2C_BASE + 8u, 0u);
    hal_i2c_ok = 1;
    return 1;
}

static int i2c_cmd(uint8_t cmd)
{
    uint16_t t = 60000u;
    uint8_t st;
    xfr_write8(I2C_BASE + 1u, cmd);
    while (1) {
        st = xfr_read8(I2C_BASE + 2u);
        if (st & 0x40u)
            break;
        if (--t == 0u)
            return 0;
    }
    xfr_write8(I2C_BASE + 2u, (uint8_t)(st & ~0x40u));
    return 1;
}

static int i2c_send(uint8_t b)
{
    xfr_write8(I2C_BASE + 6u, b);
    if (!i2c_cmd(0x0Au))
        return 0;
    return (xfr_read8(I2C_BASE + 2u) & 0x02u) == 0u;
}

int mp_hal_i2c_transfer(uint8_t i2c_id, uint8_t addr7,
                        const uint8_t *tx, uint16_t txlen,
                        uint8_t *rx, uint16_t rxlen)
{
    uint16_t i, t;
    uint8_t ab;

    if (i2c_id != 1u || !hal_i2c_ok)
        return 0;
    t = 60000u;
    while (xfr_read8(I2C_BASE + 2u) & 0x80u) {
        if (--t == 0u)
            return 0;
    }
    if (!i2c_cmd(0x01u))
        return 0;
    ab = (uint8_t)((addr7 << 1) | ((txlen == 0u && rxlen > 0u) ? 1u : 0u));
    if (!i2c_send(ab))
        goto fail;
    for (i = 0; i < txlen; i++) {
        if (!i2c_send(tx[i]))
            goto fail;
    }
    if (rxlen > 0u) {
        if (txlen > 0u) {
            if (!i2c_cmd(0x01u) || !i2c_send((uint8_t)((addr7 << 1) | 1u)))
                goto fail;
        }
        for (i = 0; i < rxlen; i++) {
            if (!i2c_cmd((i + 1u == rxlen) ? 0x0Cu : 0x0Bu))
                goto fail;
            rx[i] = xfr_read8(I2C_BASE + 7u);
        }
    }
    i2c_cmd(0x06u);
    return 1;
fail:
    i2c_cmd(0x06u);
    return 0;
}
