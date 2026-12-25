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

#ifndef MP_FS_PROBE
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
#endif

#if (MP_FS_BACKEND == MP_FS_INTERNAL)
static void expect_error(const char *source, const char *message)
{
    int rc = mp_exec_source(source);
    check(message, rc != 0 && strcmp(mp_error_msg, message) == 0);
    mp_error_clear();
}

static void test_internal_mount(void)
{
    uint8_t dir[512], after[512];
    const char *mount = "import fs\nfs.mount()\n";

    fresh();
    memset(dir, 0xff, sizeof(dir));
    dir[511] = 0x5a;
    check("tail preload", mp_hal_nvm_write(0, dir, sizeof(dir)));
    mp_fs_boot();
#ifdef MP_FS_PROBE
    expect_error(mount, "blank EEPROM directory");
    check("blank probe", mp_exec_source("print(fs.probe(), fs.probe_end())") == 0 &&
          strstr(host_output(), "blank EEPROM directory True") != NULL);
    check("probe preserves blank directory", mp_hal_nvm_read(0, after, sizeof(after)) &&
          memcmp(dir, after, sizeof(dir)) == 0);
#else
    check("blank directory initialized", mp_exec_source(mount) == 0 &&
          mp_hal_nvm_read(0, after, sizeof(after)) && !memcmp(after, "MPFS2", 5));
    check("first mount preserves sector tail", after[511] == 0x5a);
#endif

    fresh();
    memset(dir, 0, sizeof(dir));
    memcpy(dir, "MPFS2", 5);
    memcpy(dir + 8, "main.py", 7);
    dir[8 + 26] = MP_INTERNAL_FLASH_SECTORS - 1;
    dir[8 + 27] = 2;
    check("invalid entry preload", mp_hal_nvm_write(0, dir, sizeof(dir)));
    expect_error(mount, "invalid directory entry");
    expect_error("fs.list()", "fs not mounted");
    check("invalid entry preserved", mp_hal_nvm_read(0, after, sizeof(after)) &&
          memcmp(dir, after, sizeof(dir)) == 0);

    fresh();
    dir[8 + 25] = 9;
    dir[8 + 27] = 1;
    check("last sector preload", mp_hal_nvm_write(0, dir, sizeof(dir)) &&
          mp_hal_nvm_write((uint32_t)dir[8 + 26] * 512u, (const uint8_t *)"print(42)", 9));
    host_output_clear();
    mp_fs_boot();
#ifdef MP_FS_PROBE
    check("probe skips main.py", !host_output()[0]);
    check("valid probe", mp_exec_source("import fs\nprint(fs.probe())") == 0 &&
          strstr(host_output(), "MPFS2 OK") != NULL);
    expect_error("fs.write('main.py', 'x')", "read-only probe");
    expect_error("fs.remove('main.py')", "read-only probe");
#if MP_ENABLE_VFS
    check("probe reads existing file", mp_exec_source(
          "import os\nwith open('main.py', 'rb') as f:\n    assert f.read() == b'print(42)'\n") == 0);
    expect_error("open('main.py','r+')", "OSError: [Errno 30] EROFS");
    expect_error("open('main.py','a')", "OSError: [Errno 30] EROFS");
    expect_error("open('main.py','w')", "OSError: [Errno 30] EROFS");
    expect_error("open('new','xb')", "OSError: [Errno 30] EROFS");
    expect_error("os.mkdir('d')", "OSError: [Errno 30] EROFS");
    expect_error("os.remove('main.py')", "OSError: [Errno 30] EROFS");
    expect_error("os.rename('main.py','x')", "OSError: [Errno 30] EROFS");
    check("probe preserves contents", mp_hal_nvm_read((uint32_t)dir[8 + 26] * 512u, after, 9) &&
          !memcmp(after, "print(42)", 9));
#endif
#else
    check("last sector boot", strstr(host_output(), "42") != NULL);
#endif
    check("last sector remount", mp_exec_source(mount) == 0);
    check("valid directory preserved", mp_hal_nvm_read(0, after, sizeof(after)) &&
          memcmp(dir, after, sizeof(dir)) == 0);
}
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
    expect_error("import fs\nfs.mount()", "unknown EEPROM directory");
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
#ifndef MP_FS_PROBE
    test_boot_success();
    test_boot_error_recovery();
    test_boot_missing_silent();
#endif
#if (MP_FS_BACKEND == MP_FS_INTERNAL)
    test_internal_mount();
    test_internal_unknown_not_formatted();
#endif
    test_uart_read_none();

    printf("boot tests (backend %d): %d checks, %d failures (%s)\n",
           (int)MP_FS_BACKEND, checks, failures, failures ? "FAIL" : "PASS");
    return failures ? 1 : 0;
}
