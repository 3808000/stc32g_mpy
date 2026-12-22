/*
 * STC32G144K246 MicroPython-compatible firmware
 * Minimal ISR implementations.
 */
#include "stc32g144k246.h"
#include "zf_common_typedef.h"
#include "zf_driver_pit.h"
#include "isr.h"

extern void mp_hal_tick_isr(void);
extern void mp_hal_timer_isr(uint8 tslot);

#if defined(__SDCC)
#define MP_IRQ(n) __interrupt(n)
#else
#define MP_IRQ(n) interrupt n
#endif

void TM0_IRQHandler(void) MP_IRQ(TMR0_VECTOR)
{
    TCON &= (uint8)~(1u << 5);   /* clear TF0 */
    mp_hal_tick_isr();
}

void TM9_TM10_IRQHandler(void) MP_IRQ(TMR9_TMR10_VECTOR)
{
    if (TIM9_GET_FLAG) {
        TIM9_CLEAR_FLAG;
        mp_hal_timer_isr(0);
    }
    if (TIM10_GET_FLAG) {
        TIM10_CLEAR_FLAG;
        mp_hal_timer_isr(1);
    }
}
