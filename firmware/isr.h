/*
 * STC32G144K246 MicroPython-compatible firmware
 * Minimal interrupt vector table prototypes.
 */
#ifndef __ISR_H_
#define __ISR_H_

#include "stc32g144k246.h"

#if defined(__SDCC)
/* SDCC needs explicit prototypes that carry the interrupt attribute.  On
 * C251 the ISRs are defined in isr.c / the USB library with Keil-style
 * "interrupt N" syntax and no prototypes are required. */
void usb_isr(void) __interrupt(25);
void TM0_IRQHandler(void) __interrupt(TMR0_VECTOR);
void TM9_TM10_IRQHandler(void) __interrupt(TMR9_TMR10_VECTOR);
#endif

#endif /* __ISR_H_ */
