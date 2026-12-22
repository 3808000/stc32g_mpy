/*
 * Standalone tests for the host HAL simulator (host/hal_host.c).
 * Does not require the interpreter core; built by `make -C host test_hal`.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "hal_host.h"
#include "mp_hal.h"

static int checks = 0;
static int fails = 0;

#define CHECK(cond)                                                      \
    do {                                                                 \
        checks++;                                                        \
        if (!(cond)) {                                                   \
            fails++;                                                     \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
        }                                                                \
    } while (0)

static void test_time(void)
{
    host_hal_reset();

    CHECK(mp_hal_ticks_ms() == 0);
    CHECK(mp_hal_ticks_us() == 0);

    mp_hal_sleep_ms(25);
    CHECK(mp_hal_ticks_ms() == 25);
    CHECK(mp_hal_ticks_us() == 25000);

    mp_hal_sleep_us(1500);
    CHECK(mp_hal_ticks_ms() == 27);

    host_tick_advance(100);
    CHECK(mp_hal_ticks_ms() == 127);
    CHECK(mp_hal_ticks_us() == 127000);

    mp_hal_reset();
    mp_hal_reset();
    CHECK(host_reset_count() == 2);

    host_hal_reset();
    CHECK(host_reset_count() == 0);
    CHECK(mp_hal_ticks_ms() == 0);
}

static void test_console_output(void)
{
    host_hal_reset();

    CHECK(strcmp(host_output(), "") == 0);

    mp_hal_write("abc", 3);
    CHECK(strcmp(host_output(), "abc") == 0);

    mp_hal_write("def", 3);
    CHECK(strcmp(host_output(), "abcdef") == 0);

    CHECK(host_capture_enable(0) == 1);
    mp_hal_write("x", 1);
    CHECK(strcmp(host_output(), "abcdef") == 0);
    CHECK(host_capture_enable(1) == 0);

    mp_hal_write("g", 1);
    CHECK(strcmp(host_output(), "abcdefg") == 0);

    host_output_clear();
    CHECK(host_output()[0] == '\0');
}

static void test_console_input(void)
{
    host_hal_reset();

    host_input_push("hi");
    host_input_push_bytes((const uint8_t *)"\r\n", 2);

    CHECK(mp_hal_read_byte() == 'h');
    CHECK(mp_hal_read_byte() == 'i');
    CHECK(mp_hal_read_byte() == '\r');
    CHECK(mp_hal_read_byte() == '\n');

    /* Queue empty; stdin in test environment has no data. */
    CHECK(mp_hal_read_byte() == -1);
}

static void test_console_preserved_across_hal_init(void)
{
    host_hal_reset();

    host_input_push("Z");
    mp_hal_sleep_ms(5);
    mp_hal_gpio_init(0, MP_PIN_OUT, MP_PIN_PULL_NONE, 1);
    CHECK(mp_hal_gpio_read(0) == 1);

    mp_hal_init();
    CHECK(mp_hal_ticks_ms() == 0);
    CHECK(mp_hal_gpio_read(0) == 0);
    CHECK(mp_hal_read_byte() == 'Z');
}

static void test_gpio(void)
{
    host_hal_reset();

    mp_hal_gpio_init(42, MP_PIN_OUT, MP_PIN_PULL_NONE, 0);
    CHECK(mp_hal_gpio_read(42) == 0);
    CHECK(host_gpio_get_state(42) == 0);

    mp_hal_gpio_write(42, 1);
    CHECK(mp_hal_gpio_read(42) == 1);
    CHECK(host_gpio_get_state(42) == 1);

    mp_hal_gpio_toggle(42);
    CHECK(mp_hal_gpio_read(42) == 0);

    mp_hal_gpio_init(43, MP_PIN_IN, MP_PIN_PULL_UP, 0);
    host_gpio_set_input(43, 1);
    CHECK(mp_hal_gpio_read(43) == 1);
    CHECK(host_gpio_get_state(43) == 1);

    host_gpio_set_input(43, 0);
    CHECK(mp_hal_gpio_read(43) == 0);
    CHECK(host_gpio_get_state(43) == 0);

    /* Invalid pin is ignored safely. */
    mp_hal_gpio_write(200, 1);
    CHECK(mp_hal_gpio_read(200) == 0);
}

static void test_adc(void)
{
    host_hal_reset();

    uint16_t v = 0;
    CHECK(mp_hal_adc_init(5) == 1);
    CHECK(mp_hal_adc_read(5, &v) == 1);
    CHECK(v == 2048);

    host_adc_set_value(5, 1234);
    CHECK(mp_hal_adc_read(5, &v) == 1);
    CHECK(v == 1234);

    host_adc_set_value(5, 0xFFFF);
    CHECK(mp_hal_adc_read(5, &v) == 1);
    CHECK(v == 4095);

    CHECK(mp_hal_adc_read(5, NULL) == 0);
    CHECK(mp_hal_adc_init(96) == 0);
}

static void test_pwm(void)
{
    host_hal_reset();

    CHECK(host_pwm_get_freq(10) == 0);
    CHECK(host_pwm_get_duty(10) == 0);

    CHECK(mp_hal_pwm_init(10, 1000, 32768) == 1);
    CHECK(host_pwm_get_freq(10) == 1000);
    CHECK(host_pwm_get_duty(10) == 32768);

    mp_hal_pwm_set_freq(10, 2000);
    mp_hal_pwm_set_duty(10, 65535);
    CHECK(host_pwm_get_freq(10) == 2000);
    CHECK(host_pwm_get_duty(10) == 65535);

    mp_hal_pwm_deinit(10);
    CHECK(host_pwm_get_freq(10) == 0);
    CHECK(host_pwm_get_duty(10) == 0);

    CHECK(mp_hal_pwm_init(96, 1000, 0) == 0);
}

static void test_uart(void)
{
    host_hal_reset();

    CHECK(mp_hal_uart_init(1, 115200, MP_PIN_NONE, MP_PIN_NONE) == 1);
    CHECK(mp_hal_uart_init(0, 115200, MP_PIN_NONE, MP_PIN_NONE) == 0);
    CHECK(mp_hal_uart_init(9, 115200, MP_PIN_NONE, MP_PIN_NONE) == 0);
    CHECK(mp_hal_uart_init(1, 0, MP_PIN_NONE, MP_PIN_NONE) == 0);

    const uint8_t data[3] = { 'a', 'b', 'c' };
    host_uart_inject(1, data, 3);
    CHECK(mp_hal_uart_any(1) == 3);
    CHECK(mp_hal_uart_any(0) == 0);
    CHECK(mp_hal_uart_any(9) == 0);

    uint8_t b = 0;
    CHECK(mp_hal_uart_read_byte(1, &b) == 1);
    CHECK(b == 'a');
    CHECK(mp_hal_uart_any(1) == 2);

    uint8_t out[8];
    CHECK(host_uart_take(1, out, 8) == 2);
    CHECK(out[0] == 'b');
    CHECK(out[1] == 'c');
    CHECK(mp_hal_uart_any(1) == 0);
    CHECK(mp_hal_uart_read_byte(1, &b) == 0);
    CHECK(mp_hal_uart_read_byte(1, NULL) == 0);

    mp_hal_uart_write(1, (const uint8_t *)"AT\r\n", 4);
    uint16_t tlen = 0;
    const char *tx = host_uart_tx_data(1, &tlen);
    CHECK(tlen == 4);
    CHECK(strcmp(tx, "AT\r\n") == 0);

    host_uart_tx_clear(1);
    tx = host_uart_tx_data(1, &tlen);
    CHECK(tlen == 0);
    CHECK(tx[0] == '\0');

    /* Invalid UART id is ignored safely. */
    mp_hal_uart_write(0, (const uint8_t *)"x", 1);
    CHECK(strcmp(host_uart_tx_data(0, NULL), "") == 0);
}

int main(void)
{
    test_time();
    test_console_output();
    test_console_input();
    test_console_preserved_across_hal_init();
    test_gpio();
    test_adc();
    test_pwm();
    test_uart();

    printf("\n%s (%d checks, %d failures)\n",
           fails == 0 ? "PASS" : "FAIL", checks, fails);
    return fails == 0 ? 0 : 1;
}
