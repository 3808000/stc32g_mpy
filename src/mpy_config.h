/*
 * Compile-time configuration for the STC32G144K246 MicroPython firmware.
 *
 * Edit this single header to select the filesystem backend and optional
 * features.  Overrides can also be supplied on the compiler command line
 * (for example -DMP_FS_BACKEND=1 for host tests).
 */
#ifndef MPY_CONFIG_H
#define MPY_CONFIG_H

#define MP_FIRMWARE_VERSION "1.1.0"

/* ------------------------------------------------------------------------- */
/* Filesystem backend                                                        */
/* ------------------------------------------------------------------------- */
#define MP_FS_NONE      0   /* no filesystem / no main.py boot */
#define MP_FS_W25Q64    1   /* external W25Qxx on SPI2 (16 x 64 KiB) */
#define MP_FS_INTERNAL  2   /* internal EEPROM/flash at FC:2800 */

#ifndef MP_FS_BACKEND
#define MP_FS_BACKEND MP_FS_INTERNAL
#endif

#if (MP_FS_BACKEND < 0) || (MP_FS_BACKEND > 2)
#error "MP_FS_BACKEND must be MP_FS_NONE, MP_FS_W25Q64 or MP_FS_INTERNAL"
#endif

/*
 * Internal flash/EEPROM reservation, in 512-byte erase sectors.
 *
 * STC32G144K246 internal EEPROM always starts at flash address FC:2800.
 * When MP_FS_BACKEND == MP_FS_INTERNAL the linker code/constant base is moved
 * up by (MP_INTERNAL_FLASH_SECTORS * 512) bytes by tools/keil/build.py (and
 * the SDCC Makefile) so the reserved area does not overlap firmware code.
 *
 * Match STC-ISP user EEPROM to the reserved space. The hardware option has
 * a 2 KiB minimum, also reserved for external and no-filesystem builds.
 * The default internal build reserves 16 KiB (32 sectors), leaving 31 sectors
 * for files after the one-sector directory.
 */
#ifndef MP_INTERNAL_FLASH_SECTORS
#define MP_INTERNAL_FLASH_SECTORS 32
#endif

#define MP_NVM_SECTOR_SIZE 512u

#if (MP_INTERNAL_FLASH_SECTORS < 2) || (MP_INTERNAL_FLASH_SECTORS > 128)
#error "MP_INTERNAL_FLASH_SECTORS must be between 2 and 128"
#endif

/* ------------------------------------------------------------------------- */
/* Optional language / runtime features (1 = enabled, 0 = compiled out)      */
/* ------------------------------------------------------------------------- */
/* Standard file objects and path operations on the selected volume. */
#ifndef MP_ENABLE_VFS
#define MP_ENABLE_VFS (MP_FS_BACKEND != MP_FS_NONE)
#endif
#if MP_ENABLE_VFS && (MP_FS_BACKEND == MP_FS_NONE)
#error "MP_ENABLE_VFS requires a filesystem backend"
#endif
#ifndef MP_ENABLE_MATH
#define MP_ENABLE_MATH 1       /* import math */
#endif
#ifndef MP_ENABLE_GC
#define MP_ENABLE_GC 1         /* import gc */
#endif
#ifndef MP_ENABLE_OS
#define MP_ENABLE_OS 1         /* import os */
#endif
#ifndef MP_ENABLE_EVAL_EXEC
#define MP_ENABLE_EVAL_EXEC 1  /* eval() / exec() builtins */
#endif
#ifndef MP_ENABLE_REPL_PASTE
#define MP_ENABLE_REPL_PASTE 1 /* MicroPython raw-paste REPL mode */
#endif

#endif /* MPY_CONFIG_H */