/*
 * Portable REPL (friendly REPL + raw REPL protocol compatible with mpremote).
 */
#ifndef MP_REPL_H
#define MP_REPL_H

#include <stdint.h>

/* Reset REPL state (called on boot and soft reset internally). */
void mp_repl_init(void);

/* Feed one byte into the REPL state machine. Used by mp_repl_run and tests. */
void mp_repl_feed(uint8_t c);

/* Run forever, reading bytes from mp_hal_read_byte(). */
void mp_repl_run(void);

/* Print the friendly banner + prompt. */
void mp_repl_banner(void);

#endif /* MP_REPL_H */
