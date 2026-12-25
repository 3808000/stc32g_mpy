/*
 * mpy_host: PC command-line runner for the STC32G MicroPython-compatible core.
 *
 * Usage:
 *   mpy_host                 interactive REPL on stdin/stdout
 *   mpy_host -c "<code>"     execute source string
 *   mpy_host file.py         execute a source file (max 64 KiB)
 *   mpy_host -h | --help     show usage
 */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#endif

#include "hal_host.h"
#include "mp_hal.h"
#include "mp_repl.h"
#include "mpy.h"

#define HOST_MAX_SOURCE 65536u

static void usage(FILE *f, const char *prog)
{
    fprintf(f,
            "usage: %s [file.py]\n"
            "       %s -c \"<code>\"\n"
            "       %s\n",
            prog, prog, prog);
}

static void print_traceback(const char *filename)
{
    const char *msg = mp_error_msg;
    uint16_t line = mp_error_line;

    if (msg[0] == '\0' && mp_parse_error[0] != '\0') {
        msg = mp_parse_error;
        line = mp_parse_errline;
    }
    if (msg[0] == '\0') {
        msg = "error";
    }

    fprintf(stderr, "Traceback (most recent call last):\n");
    fprintf(stderr, "  File \"%s\", line %u, in <module>\n",
            filename, (unsigned)(line ? line : 1u));
    fprintf(stderr, "%s\n", msg);
}

/* Returns process exit code: 0 on success, 1 on runtime/parse error. */
static int run_source(const char *src, const char *filename)
{
    mp_error_clear();
    int rc = mp_exec_source(src);
    if (rc != 0) {
        print_traceback(filename);
        return 1;
    }
    return 0;
}

static int run_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "mpy_host: cannot open '%s': %s\n",
                path, strerror(errno));
        return 1;
    }

    char *buf = (char *)malloc((size_t)HOST_MAX_SOURCE + 1u);
    if (!buf) {
        fprintf(stderr, "mpy_host: out of memory\n");
        fclose(f);
        return 1;
    }

    size_t n = fread(buf, 1, (size_t)HOST_MAX_SOURCE + 1u, f);
    int read_err = ferror(f);
    fclose(f);

    if (read_err) {
        fprintf(stderr, "mpy_host: error reading '%s'\n", path);
        free(buf);
        return 1;
    }
    if (n > (size_t)HOST_MAX_SOURCE) {
        fprintf(stderr, "mpy_host: '%s' too large (max %u bytes)\n",
                path, (unsigned)HOST_MAX_SOURCE);
        free(buf);
        return 1;
    }
    buf[n] = '\0';

    host_hal_reset();
    mp_init();
    mp_fs_boot();

    int rc = run_source(buf, path);
    free(buf);
    return rc;
}

static int run_code(const char *code)
{
    host_hal_reset();
    mp_init();
    mp_fs_boot();
    return run_source(code, "<string>");
}

static int run_repl(void)
{
    host_hal_reset();
    mp_init();
    mp_fs_boot();
    host_set_realtime(1);
    host_capture_enable(0);
    mp_repl_init();
    mp_repl_banner();
    mp_repl_run();
    return 0;
}

int main(int argc, char **argv)
{
#if defined(_WIN32)
    /* Keep console I/O byte-transparent: the HAL already emits CRLF. */
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    if (argc <= 1) {
        return run_repl();
    }

    if (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0) {
        usage(stdout, argv[0]);
        return 0;
    }

    if (strcmp(argv[1], "-c") == 0) {
        if (argc < 3) {
            fprintf(stderr, "mpy_host: -c requires a code argument\n");
            usage(stderr, argv[0]);
            return 2;
        }
#if defined(_WIN32)
        /* Narrow argv uses the system code page, while source files and the
         * raw REPL use UTF-8. Recover the original Unicode argument. */
        int count, rc = 1;
        wchar_t **args = CommandLineToArgvW(GetCommandLineW(), &count);
        int n = args && count >= 3 ? WideCharToMultiByte(CP_UTF8, 0, args[2], -1,
                                                       NULL, 0, NULL, NULL) : 0;
        char *src = n ? malloc((size_t)n) : NULL;
        if (src && WideCharToMultiByte(CP_UTF8, 0, args[2], -1, src, n, NULL, NULL)) {
            rc = run_code(src);
        } else {
            fprintf(stderr, "mpy_host: cannot decode -c argument\n");
        }
        free(src);
        LocalFree(args);
        return rc;
#else
        return run_code(argv[2]);
#endif
    }

    if (argv[1][0] == '-' && argv[1][1] != '\0') {
        fprintf(stderr, "mpy_host: unknown option '%s'\n", argv[1]);
        usage(stderr, argv[0]);
        return 2;
    }

    return run_file(argv[1]);
}
