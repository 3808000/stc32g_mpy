/* STC32G144K246 timer callbacks. Slots 0 and 1 use TIM9 and TIM10. */
#include "mp_hal.h"
#include "stc32g144k246.h"
#include "zf_common_typedef.h"
#include "zf_common_clock.h"

extern uint32 system_clock;

/* Keil's device header supplies absolute volatile far register lvalues. */
#if defined(__C251__)
#define TIMER_READ(reg)       (reg)
#define TIMER_WRITE(reg, val) ((reg) = (uint8_t)(val))
#else
#define TIMER_READ(reg)       xfr_read8(XFR_ADDR_##reg)
#define TIMER_WRITE(reg, val) xfr_write8(XFR_ADDR_##reg, (uint8_t)(val))
#endif

static volatile uint8_t hal_timer_pending;

void mp_hal_timer_stop(uint8_t tslot)
{
    uint8_t ea, run, enable;
    if (tslot > 1u) return;
    run = tslot ? 0x80u : 0x08u;
    enable = tslot ? 0x10u : 0x01u;
    ea = EA;
    EA = 0;
    TIMER_WRITE(T10T9M, TIMER_READ(T10T9M) & ~run);
    /* IF and R occupy the same bit in their respective registers. */
    TIMER_WRITE(T10T9CFG, TIMER_READ(T10T9CFG) & ~(run | enable));
    hal_timer_pending &= (uint8_t)~(1u << tslot);
    if (ea) EA = 1;
}

int mp_hal_timer_start(uint8_t tslot, uint32_t period_ms)
{
    uint32_t clocks;
    uint16_t reload;
    uint8_t div, ea, mode, mask, enable, ok;

    if (tslot > 1u || !period_ms || period_ms > 2000u) return 0;
    clocks = period_ms * (system_clock / 1000UL);
    mode = 0x0au; /* run, internal clock, 1T */
    if (clocks > 255UL * 65535UL) {
        clocks /= 12UL;
        mode = 0x08u;
    }
    if (!clocks || clocks > 255UL * 65535UL) return 0;
    div = (uint8_t)(clocks >> 16);
    reload = (uint16_t)(65536UL - clocks / (div + 1u));
    mask = tslot ? 0xf0u : 0x0fu;
    enable = tslot ? 0x10u : 0x01u;
    if (tslot) mode <<= 4;

    mp_hal_timer_stop(tslot);
    if (tslot) {
        TIMER_WRITE(TM10PS, div);
        TIMER_WRITE(T10L, reload);
        TIMER_WRITE(T10H, reload >> 8);
    } else {
        TIMER_WRITE(TM9PS, div);
        TIMER_WRITE(T9L, reload);
        TIMER_WRITE(T9H, reload >> 8);
    }
    ea = EA;
    EA = 0;
    TIMER_WRITE(T10T9M, (TIMER_READ(T10T9M) & ~mask) | mode);
    TIMER_WRITE(T10T9CFG, TIMER_READ(T10T9CFG) | enable);
    ok = (TIMER_READ(T10T9M) & mask) == mode && (TIMER_READ(T10T9CFG) & enable);
    if (ea) EA = 1;
    if (!ok) mp_hal_timer_stop(tslot);
    return ok;
}

uint8_t mp_hal_timer_take_pending(void)
{
    uint8_t mask, ea;
    ea = EA;
    EA = 0;
    mask = hal_timer_pending;
    hal_timer_pending = 0;
    if (ea) EA = 1;
    return mask;
}

void mp_hal_timer_isr(uint8_t tslot)
{
    hal_timer_pending |= tslot ? 2u : 1u;
}
