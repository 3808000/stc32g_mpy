#ifndef MP_OBJ_INTERNAL_H
#define MP_OBJ_INTERNAL_H

#include "mpy.h"

/*
 * Value-aware type name helper. mpy.h's mp_type_name() only receives the
 * value tag, so it cannot see MpInstance.cls; runtime code that needs
 * "Pin"/"ADC"/"PWM"/"UART" for instances should use this helper.
 */
const char *mp_type_name_value(MpValue v);

#endif /* MP_OBJ_INTERNAL_H */
