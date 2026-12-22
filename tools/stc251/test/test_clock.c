#include "zf_common_clock.h"
#include "zf_driver_delay.h"
#include "zf_driver_gpio.h"
void main(void)
{
    clock_init(SYSTEM_CLOCK_96M);
    gpio_init(IO_P52, GPO, 1, GPO_PUSH_PULL);
    while (1) {
        gpio_set_level(IO_P52, 0);
        system_delay_ms(200);
        gpio_set_level(IO_P52, 1);
        system_delay_ms(200);
    }
}
