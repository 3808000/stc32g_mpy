/*
 * Boot regression tests for src/mp_fs.c using the real interpreter and host HAL.
 * Compiled and run once for each filesystem backend (MP_FS_BACKEND=1 and =2).
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "hal_host.h"
#include "mp_hal.h"
#include "mpy.h"

static int checks;
static int failures;

static void check(const char *name, int ok)
{
    checks++;
    if (!ok) {
        failures++;
        fprintf(stderr, "FAIL: %s (output=\"%s\")\n", name, host_output());
    }
}

static void fresh(void)
{
    host_hal_reset();
    mp_init();
}

static void test_boot_success(void)
{
    int rc;

    fresh();
    rc = mp_exec_source(
        "import fs\n"
        "fs.mount()\n"
        "fs.write('main.py', \"print('boot ok')\\n\")\n");
    if (rc != 0) {
        check("success setup", 0);
        return;
    }
    mp_soft_reset();
    host_output_clear();
    mp_fs_boot();
    check("boot success output", strstr(host_output(), "boot ok") != NULL);
    check("boot success no error", strstr(host_output(), "main.py:") == NULL);
}

static void test_boot_error_recovery(void)
{
    int rc;

    fresh();
    rc = mp_exec_source(
        "import fs\n"
        "fs.mount()\n"
        "fs.write('main.py', \"print('pre')\\nraise ValueError('bootfail')\\n\")\n");
    if (rc != 0) {
        check("error setup", 0);
        return;
    }

    mp_soft_reset();
    host_output_clear();
    mp_fs_boot();
    check("error pre output", strstr(host_output(), "pre") != NULL);
    check("error reported", strstr(host_output(), "main.py:") != NULL &&
                            strstr(host_output(), "bootfail") != NULL);
    check("error cleared", mp_error == 0);

    host_output_clear();
    rc = mp_exec_source("print('after boot')");
    check("post-error exec", rc == 0 &&
          strstr(host_output(), "after boot") != NULL);
}

static void test_boot_missing_silent(void)
{
    fresh();
    host_output_clear();
    mp_fs_boot();
    check("missing main silent", host_output()[0] == '\0');
}

#if (MP_FS_BACKEND == MP_FS_INTERNAL)
static void test_internal_unknown_not_formatted(void)
{
    static const uint8_t unknown[16] = {
        'N', 'O', 'T', 'M', 'P', 'F', 'S', '2',
        0x11, 0x22, 0x33, 0x44, 5, 6, 7, 8
    };
    uint8_t after[16];

    host_hal_reset();
    check("nvm preload", mp_hal_nvm_write(0, unknown, sizeof(unknown)) == 1);
    mp_init();
    host_output_clear();
    mp_fs_boot();
    check("unknown dir silent", host_output()[0] == '\0');
    memset(after, 0, sizeof(after));
    check("nvm readback", mp_hal_nvm_read(0, after, sizeof(after)) == 1);
    check("nvm not formatted", memcmp(after, unknown, sizeof(unknown)) == 0);
}
#endif

static void test_uart_read_none(void)
{
    static const uint8_t rx[4] = { 'a', 'b', 'c', 'd' };
    int rc;

    fresh();
    host_uart_inject(1, rx, (uint16_t)sizeof(rx));
    host_output_clear();
    rc = mp_exec_source(
        "from machine import UART\n"
        "u = UART(1, 115200)\n"
        "print(u.read(None))\n");
    check("uart read(None)", rc == 0 &&
          strstr(host_output(), "[97, 98, 99, 100]") != NULL &&
          mp_hal_uart_any(1) == 0);
}

int main(void)
{
    test_boot_success();
    test_boot_error_recovery();
    test_boot_missing_silent();
#if (MP_FS_BACKEND == MP_FS_INTERNAL)
    test_internal_unknown_not_formatted();
#endif
    test_uart_read_none();

    printf("boot tests (backend %d): %d checks, %d failures (%s)\n",
           (int)MP_FS_BACKEND, checks, failures, failures ? "FAIL" : "PASS");
    return failures ? 1 : 0;
}
