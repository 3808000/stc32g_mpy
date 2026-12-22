/*
 * STC32G144K246 MicroPython-compatible firmware entry point.
 *
 * Build target: SDCC mcs251 (32-bit / Source mode).
 */
#include "isr.h"                 /* minimal vector prototypes (USB + Timer0) */
#include "zf_common_clock.h"     /* clock_init(), SYSTEM_CLOCK_96M */
#include "mpy.h"
#include "mp_hal.h"
#include "mp_repl.h"

/* stc32g144k246.h (Keil) defines a "main" wrapper macro that injects a
 * dangling sprintf() call; drop it so the firmware entry point is plain. */
#undef main

void main(void)
{
    clock_init(SYSTEM_CLOCK_96M);   /* 96 MHz, same configuration as the library demo */
    mp_hal_init();                  /* USB CDC console, 1 ms tick, peripheral state */
    mp_init();                      /* portable runtime / heap / globals */
    mp_repl_init();
    mp_repl_banner();
    mp_fs_boot();                   /* auto-run main.py from W25Q64 if mounted */
    mp_repl_run();                  /* does not return */

    while (1)
    {
    }
}
