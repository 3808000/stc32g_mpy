/*
 * Minimal <stdint.h> for the Keil C251 toolchain (which ships no stdint.h).
 * C251: int is 16-bit, long is 32-bit, pointers are 4-byte generic/far.
 */
#ifndef MP_KEIL_STDINT_H
#define MP_KEIL_STDINT_H

typedef signed char        int8_t;
typedef unsigned char      uint8_t;
typedef signed int         int16_t;
typedef unsigned int       uint16_t;
typedef signed long        int32_t;
typedef unsigned long      uint32_t;

typedef signed char        int_least8_t;
typedef unsigned char      uint_least8_t;
typedef signed int         int_least16_t;
typedef unsigned int       uint_least16_t;
typedef signed long        int_least32_t;
typedef unsigned long      uint_least32_t;

typedef signed char        int_fast8_t;
typedef unsigned char      uint_fast8_t;
typedef signed int         int_fast16_t;
typedef unsigned int       uint_fast16_t;
typedef signed long        int_fast32_t;
typedef unsigned long      uint_fast32_t;

typedef signed long        intptr_t;
typedef unsigned long      uintptr_t;

#define INT8_MIN      (-128)
#define INT8_MAX      (127)
#define UINT8_MAX     (255u)
#define INT16_MIN     (-32767 - 1)
#define INT16_MAX     (32767)
#define UINT16_MAX    (65535u)
#define INT32_MIN     (-2147483647L - 1L)
#define INT32_MAX     (2147483647L)
#define UINT32_MAX    (4294967295UL)

#endif /* MP_KEIL_STDINT_H */