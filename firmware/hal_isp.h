#ifndef HAL_ISP_H
#define HAL_ISP_H

#include <stdint.h>

/* Track Ctrl-A/B on receipt, even if a whole raw command arrives in one
 * packet before the main loop runs. A bytes literal can contain the magic. */
static uint8_t hal_isp_feed(uint8_t *state, uint8_t b)
{
    static const uint8_t magic[] = { '@', 'S', 'T', 'C', 'I', 'S', 'P', '#' };
    if (b == 0x01u) *state = 0xffu;
    else if (b == 0x02u) *state = 0u;
    else if (*state != 0xffu) {
        if (b == magic[*state]) {
            if (++(*state) == sizeof(magic)) {
                *state = 0u;
                return 1u;
            }
        } else {
            *state = b == '@' ? 1u : 0u;
        }
    }
    return 0u;
}

#endif
