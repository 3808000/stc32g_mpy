/*
 * Hardware abstraction layer for the STC32G MicroPython-compatible firmware.
 *
 * Pin IDs are encoded uniformly as (port_index * 8 + bit), where port_index
 * is 0..11 for P0..P9, PA, PB (matching the STC gpio_pin_enum order).
 * Example: P5.2 -> 5*8+2 = 42.
 *
 * Implementations:
 *   firmware/hal_stc32.c  - real STC32G144K246 hardware (SDCC mcs251)
 *   host/hal_host.c       - PC simulator used by tests and host REPL
 */
#ifndef MP_HAL_H
#define MP_HAL_H

#include <stdint.h>
#include "mpy_config.h"

#define MP_PIN_NONE 0xFFFFu

/* Pin modes */
#define MP_PIN_IN           0
#define MP_PIN_OUT          1
#define MP_PIN_OPEN_DRAIN   2

/* Pull modes */
#define MP_PIN_PULL_NONE    0
#define MP_PIN_PULL_UP      1
#define MP_PIN_PULL_DOWN    2

/* Console */
void mp_hal_init(void);
void mp_hal_write(const char *buf, uint16_t len);
int  mp_hal_read_byte(void);          /* 0..255, or -1 when no data */

/* Time / reset */
uint32_t mp_hal_ticks_ms(void);
uint32_t mp_hal_ticks_us(void);
void     mp_hal_sleep_ms(uint32_t ms);
void     mp_hal_sleep_us(uint32_t us);
void     mp_hal_reset(void);

/* GPIO */
void    mp_hal_gpio_init(uint16_t pin, uint8_t mode, uint8_t pull, uint8_t level);
void    mp_hal_gpio_write(uint16_t pin, uint8_t level);
uint8_t mp_hal_gpio_read(uint16_t pin);
void    mp_hal_gpio_toggle(uint16_t pin);

/* ADC (12-bit result 0..4095). Returns 1 on success, 0 if pin has no ADC. */
int mp_hal_adc_init(uint16_t pin);
int mp_hal_adc_read(uint16_t pin, uint16_t *out);

/* PWM. duty is 0..65535 (0 = off, 65535 = full on). Returns 1 on success. */
int  mp_hal_pwm_init(uint16_t pin, uint32_t freq, uint16_t duty);
void mp_hal_pwm_set_freq(uint16_t pin, uint32_t freq);
void mp_hal_pwm_set_duty(uint16_t pin, uint16_t duty);
void mp_hal_pwm_deinit(uint16_t pin);

/* UART. uart_id is 1..8. tx_pin/rx_pin are MP_PIN_NONE when omitted.
 * Returns 1 on success, 0 if the UART id / pin combination is unsupported. */
int      mp_hal_uart_init(uint8_t uart_id, uint32_t baud,
                          uint16_t tx_pin, uint16_t rx_pin);
void     mp_hal_uart_write(uint8_t uart_id, const uint8_t *buf, uint16_t len);
int      mp_hal_uart_read_byte(uint8_t uart_id, uint8_t *out);
uint16_t mp_hal_uart_any(uint8_t uart_id);

/* ------------------------------------------------------------------------- */
/* Hardware SPI                                                              */
/* ------------------------------------------------------------------------- */
/* spi_id: 1..3 (SPI1..SPI3), freq in Hz, mode 0..3, pins are pin IDs.
 * Returns 1 on success. */
int mp_hal_spi_init(uint8_t spi_id, uint32_t freq, uint8_t mode,
                    uint16_t sck, uint16_t mosi, uint16_t miso);
/* Full-duplex byte transfer. tx or rx may be NULL (tx NULL sends 0xFF,
 * rx NULL discards received bytes). Returns 1 on success. */
int mp_hal_spi_transfer(uint8_t spi_id, const uint8_t *tx, uint8_t *rx,
                        uint16_t len);

/* ------------------------------------------------------------------------- */
/* Hardware I2C (master)                                                     */
/* ------------------------------------------------------------------------- */
/* i2c_id: 1..2 (I2C1/I2C2), freq in Hz, scl/sda are pin IDs. Returns 1 ok. */
int mp_hal_i2c_init(uint8_t i2c_id, uint32_t freq, uint16_t scl, uint16_t sda);
/* One I2C transaction. txlen==0 && rxlen==0 probes the address.
 * Returns 1 when all bytes/address were ACKed, 0 on NACK/timeout. */
int mp_hal_i2c_transfer(uint8_t i2c_id, uint8_t addr7,
                        const uint8_t *tx, uint16_t txlen,
                        uint8_t *rx, uint16_t rxlen);

/* ------------------------------------------------------------------------- */
/* Internal data flash / EEPROM (MP_FS_BACKEND == MP_FS_INTERNAL)            */
/* ------------------------------------------------------------------------- */
/* Initialize the internal NVM controller; returns 1 on success. */
int  mp_hal_nvm_init(void);
/* Read/write/erase 512-byte sectors.  Addresses are offsets from the start
 * of the internal EEPROM area (flash FC:2800 + addr).  Returns 1 on success. */
int  mp_hal_nvm_read(uint32_t addr, uint8_t *buf, uint16_t len);
int  mp_hal_nvm_write(uint32_t addr, const uint8_t *buf, uint16_t len);
int  mp_hal_nvm_erase_sector(uint32_t addr);

/* ------------------------------------------------------------------------- */
/* Timer callbacks                                                           */
/* ------------------------------------------------------------------------- */
/* Slots 0 and 1 map to TIM9 and TIM10 on target.
 * period_ms is 1..2000 (1ms tick ISR is TIM0 and is not available here). */
int      mp_hal_timer_start(uint8_t tslot, uint32_t period_ms);
void     mp_hal_timer_stop(uint8_t tslot);
/* Returns a bitmask of slots that fired since the last call and clears it. */
uint8_t  mp_hal_timer_take_pending(void);

#endif /* MP_HAL_H */
