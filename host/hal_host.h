/*
 * Host (PC) simulator for the STC32G firmware HAL.
 *
 * Implements mp_hal.h on top of stdio plus a set of test/inspection helpers
 * declared here. All simulated state is process-global and reset by
 * host_hal_reset().
 */
#ifndef HAL_HOST_H
#define HAL_HOST_H

#include <stdint.h>

/* Reset every piece of simulated state: console input/output buffers, tick,
 * GPIO/ADC/PWM/UART state, reset counter and realtime mode (off). */
void host_hal_reset(void);

/* Console input injection. Queued bytes are returned by mp_hal_read_byte()
 * before stdin is consulted. */
void host_input_push(const char *s);
void host_input_push_bytes(const uint8_t *buf, uint32_t len);

/* Captured output (always NUL terminated). */
const char *host_output(void);
void       host_output_clear(void);
/* Enable/disable in-memory capture (default on). Returns previous state. */
int        host_capture_enable(int on);

/* When on, sleep_ms/sleep_us really wait; read_byte blocks on stdin.
 * When off (default), sleeps only advance the virtual tick and read_byte
 * polls stdin without blocking. */
void host_set_realtime(int on);

/* Advance the virtual millisecond tick. */
void host_tick_advance(uint32_t ms);

/* GPIO simulation helpers. */
int  host_gpio_get_state(uint16_t pin);          /* output level, or input level if input */
void host_gpio_set_input(uint16_t pin, uint8_t level);

/* ADC simulation helper. */
void host_adc_set_value(uint16_t pin, uint16_t raw);

/* PWM simulation helpers. */
uint32_t host_pwm_get_freq(uint16_t pin);
uint16_t host_pwm_get_duty(uint16_t pin);

/* UART simulation helpers (ids 1..8). */
void     host_uart_inject(uint8_t id, const uint8_t *data, uint16_t len);
uint16_t host_uart_take(uint8_t id, uint8_t *buf, uint16_t max);
/* Transmit log: bytes passed to mp_hal_uart_write() for that UART. */
const char *host_uart_tx_data(uint8_t id, uint16_t *len);
void        host_uart_tx_clear(uint8_t id);

/* Number of times mp_hal_reset() has been invoked since host_hal_reset(). */
int host_reset_count(void);

#endif /* HAL_HOST_H */
