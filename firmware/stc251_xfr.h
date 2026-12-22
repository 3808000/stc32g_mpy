/*
 * STC32G144K246 XFR helpers for the STC IDE C251 compiler.
 *
 * The Seekfree Keil library names its XFR registers as absolute far-pointer
 * macros (e.g. TM9PS at 0x7EFBC0).  The SDCC port of this firmware used
 * xfr_write8()/xfr_or8()/xfr_and8() helpers instead.  This header provides
 * the same helpers on top of 12-bit XFR offsets for the C251 build and maps
 * the XFR_ADDR_* names used by the HAL to the library's offsets.
 */
#ifndef STC251_XFR_H
#define STC251_XFR_H

#include "zf_common_typedef.h"

#define XFR_ADDR_CLKSEL       0xFE00u
#define XFR_ADDR_XOSCCR       0xFE03u
#define XFR_ADDR_IRC48MCR     0xFE07u
#define XFR_ADDR_SPI_CLKDIV   0xFE90u
#define XFR_ADDR_TM0PS        0xFEA0u
#define XFR_ADDR_P_SWX1       0xFD69u
#define XFR_ADDR_TM9PS        0xFBC0u
#define XFR_ADDR_TM10PS       0xFBC1u
#define XFR_ADDR_T10T9CFG     0xFBC2u
#define XFR_ADDR_T10T9M       0xFBC3u
#define XFR_ADDR_T10H         0xFBC4u
#define XFR_ADDR_T10L         0xFBC5u
#define XFR_ADDR_T9H          0xFBC6u
#define XFR_ADDR_T9L          0xFBC7u

#define XFR_PTR(addr)   ((volatile uint8 far *)(0x7E0000UL + (uint32)(addr)))

static void xfr_write8(uint16 addr, uint8 value)
{
    *XFR_PTR(addr) = value;
}

static uint8 xfr_read8(uint16 addr)
{
    return *XFR_PTR(addr);
}

static void xfr_or8(uint16 addr, uint8 value)
{
    *XFR_PTR(addr) |= value;
}

static void xfr_and8(uint16 addr, uint8 value)
{
    *XFR_PTR(addr) &= value;
}

#endif /* STC251_XFR_H */
