/*
 * Tiny replacements for library helpers whose full modules are not linked.
 */
#include "stc32g144k246.h"

void interrupt_global_disable(void)
{
    EA = 0;
}

void interrupt_global_enable(void)
{
    EA = 1;
}
