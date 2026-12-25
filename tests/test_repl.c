/*
 * Standalone host test for src/mp_repl.c.
 *
 * Provides fake HAL / runtime stubs, feeds bytes with mp_repl_feed() and
 * checks the captured output. Build:
 *   gcc -Wall -Wextra -I src src/mp_repl.c tests/test_repl_agent.c -o /tmp/test_repl
 */
#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include "mpy.h"
#include "mp_ast.h"
#include "mp_hal.h"
#include "mp_repl.h"
#include "../firmware/hal_isp.h"

/* ------------------------------------------------------------------------- */
/* Capture output                                                            */
/* ------------------------------------------------------------------------- */
static char out_buf[65536];
static size_t out_len;

static void out_reset(void)
{
    out_len = 0;
    out_buf[0] = '\0';
}

static void out_add(const char *buf, size_t len)
{
    if (out_len + len >= sizeof(out_buf)) {
        len = sizeof(out_buf) - 1 - out_len;
    }
    memcpy(out_buf + out_len, buf, len);
    out_len += len;
    out_buf[out_len] = '\0';
}

void mp_hal_write(const char *buf, uint16_t len)
{
    out_add(buf, len);
}

int mp_hal_read_byte(void)
{
    return -1;
}

static void dump_out(void)
{
    size_t i;
    fprintf(stderr, "  output (%lu bytes): \"", (unsigned long)out_len);
    for (i = 0; i < out_len; i++) {
        unsigned char c = (unsigned char)out_buf[i];
        if (c == '\r') fputs("\\r", stderr);
        else if (c == '\n') fputs("\\n", stderr);
        else if (c < 0x20 || c >= 0x7F) fprintf(stderr, "\\x%02X", c);
        else fputc(c, stderr);
    }
    fputs("\"\n", stderr);
}

static int failures;
static int checks;

static void check_exact_n(const char *name, const char *exp, size_t exp_len)
{
    checks++;
    if (out_len != exp_len || memcmp(out_buf, exp, exp_len) != 0) {
        failures++;
        fprintf(stderr, "FAIL: %s\n", name);
        fprintf(stderr, "  expected (%lu bytes): \"", (unsigned long)exp_len);
        {
            size_t i;
            for (i = 0; i < exp_len; i++) {
                unsigned char c = (unsigned char)exp[i];
                if (c == '\r') fputs("\\r", stderr);
                else if (c == '\n') fputs("\\n", stderr);
                else if (c < 0x20 || c >= 0x7F) fprintf(stderr, "\\x%02X", c);
                else fputc(c, stderr);
            }
        }
        fputs("\"\n", stderr);
        dump_out();
    }
}

static void check_exact(const char *name, const char *exp)
{
    check_exact_n(name, exp, strlen(exp));
}

static void check_contains(const char *name, const char *needle)
{
    size_t nlen = strlen(needle);
    size_t i;
    int found = 0;

    checks++;
    if (out_len >= nlen) {
        for (i = 0; i + nlen <= out_len; i++) {
            if (memcmp(out_buf + i, needle, nlen) == 0) {
                found = 1;
                break;
            }
        }
    }
    if (!found) {
        failures++;
        fprintf(stderr, "FAIL: %s (missing \"%s\")\n", name, needle);
        dump_out();
    }
}

static void check_int(const char *name, long got, long exp)
{
    checks++;
    if (got != exp) {
        failures++;
        fprintf(stderr, "FAIL: %s (got %ld, expected %ld)\n", name, got, exp);
    }
}

static void feed_str(const char *s)
{
    while (*s != '\0') {
        mp_repl_feed((uint8_t)(unsigned char)*s++);
    }
}

/* ------------------------------------------------------------------------- */
/* Runtime stubs                                                             */
/* ------------------------------------------------------------------------- */
uint8_t mp_error;
char mp_error_msg[96];
uint16_t mp_error_line;
volatile uint8_t mp_interrupt;
uint8_t mp_exc_type;
char mp_parse_error[96];
uint16_t mp_parse_errline;

const char *mp_exc_name(uint8_t type)
{
    switch (type) {
    case MP_EXC_EXCEPTION:         return "Exception";
    case MP_EXC_VALUE_ERROR:       return "ValueError";
    case MP_EXC_TYPE_ERROR:        return "TypeError";
    case MP_EXC_NAME_ERROR:        return "NameError";
    case MP_EXC_ZERO_DIVISION_ERROR: return "ZeroDivisionError";
    case MP_EXC_INDEX_ERROR:       return "IndexError";
    case MP_EXC_KEY_ERROR:         return "KeyError";
    case MP_EXC_ASSERTION_ERROR:   return "AssertionError";
    case MP_EXC_RUNTIME_ERROR:     return "RuntimeError";
    case MP_EXC_ATTRIBUTE_ERROR:   return "AttributeError";
    case MP_EXC_SYNTAX_ERROR:      return "SyntaxError";
    case MP_EXC_IMPORT_ERROR:      return "ImportError";
    case MP_EXC_MEMORY_ERROR:      return "MemoryError";
    case MP_EXC_OVERFLOW_ERROR:    return "OverflowError";
    case MP_EXC_KEYBOARD_INTERRUPT: return "KeyboardInterrupt";
    default:                       return "RuntimeError";
    }
}

static int g_soft_resets;
static int g_exec_calls;
static int g_eval_calls;
static int g_parse_calls;
static char g_last_src[8192];

static void copy_last_src(const char *s)
{
    size_t n = strlen(s);
    if (n >= sizeof(g_last_src)) {
        n = sizeof(g_last_src) - 1;
    }
    memcpy(g_last_src, s, n);
    g_last_src[n] = '\0';
}

void mp_error_clear(void)
{
    mp_error = 0;
    mp_error_msg[0] = '\0';
    mp_error_line = 0;
    mp_exc_type = MP_EXC_NONE;
}

static void set_error(uint8_t type, uint16_t line, const char *msg)
{
    mp_error = 1;
    mp_exc_type = type;
    mp_error_line = line;
    snprintf(mp_error_msg, sizeof(mp_error_msg), "%s", msg);
}

void mp_soft_reset(void)
{
    g_soft_resets++;
}

static MpValue mk_none(void)
{
    MpValue v;
    v.type = MP_NONE;
    v.u.i = 0;
    return v;
}

static MpValue mk_int(mp_int_t x)
{
    MpValue v;
    v.type = MP_INT;
    v.u.i = x;
    return v;
}

static struct {
    MpObj h;
    uint16_t len;
    char data[24];
} g_repr_obj;

MpValue mp_to_repr(MpValue v)
{
    MpValue r = mk_none();
    char tmp[16];
    int n = 0;

    g_repr_obj.h.ref = 0xFFFFu;
    g_repr_obj.h.type = MP_STR;
    if (v.type == MP_INT) {
        mp_int_t x = v.u.i;
        char rev[16];
        int m = 0;
        if (x == 0) {
            tmp[n++] = '0';
        } else {
            uint32_t ux;
            int neg = 0;
            if (x < 0) {
                neg = 1;
                ux = (uint32_t)(-x);
            } else {
                ux = (uint32_t)x;
            }
            while (ux != 0 && m < (int)sizeof(rev)) {
                rev[m++] = (char)('0' + (ux % 10u));
                ux /= 10u;
            }
            if (neg) tmp[n++] = '-';
            while (m > 0) tmp[n++] = rev[--m];
        }
        tmp[n] = '\0';
        memcpy(g_repr_obj.data, tmp, (size_t)n + 1u);
        g_repr_obj.len = (uint16_t)n;
        r.type = MP_STR;
        r.u.p = &g_repr_obj;
    }
    return r;
}

void mp_release(MpValue v)
{
    (void)v;
}

struct MpNode *mp_parse(const char *src)
{
    static struct MpNode node;

    g_parse_calls++;
    memset(&node, 0, sizeof(node));
    if (strstr(src, "syntaxbad") != NULL) {
        strcpy(mp_parse_error, "invalid syntax");
        mp_parse_errline = 1;
        return NULL;
    }
    if (strncmp(src, "print", 5) == 0) {
        node.kind = N_CALL;
        return &node;
    }
    if (strchr(src, '+') != NULL || strchr(src, '/') != NULL) {
        node.kind = N_BINARY;
        return &node;
    }
    if (strchr(src, '=') != NULL) {
        node.kind = N_ASSIGN;
        return &node;
    }
    return NULL;
}

int mp_exec_source(const char *src)
{
    g_exec_calls++;
    copy_last_src(src);
    if (strcmp(src, "boom") == 0) {
        set_error(MP_EXC_RUNTIME_ERROR, 1, "boom happened");
        return -1;
    }
    if (strcmp(src, "missing") == 0) {
        set_error(MP_EXC_NAME_ERROR, 1, "name 'missing' is not defined");
        return -1;
    }
    if (strcmp(src, "1/0") == 0) {
        set_error(MP_EXC_ZERO_DIVISION_ERROR, 1, "division by zero");
        return -1;
    }
    if (strcmp(src, "typeboom") == 0) {
        set_error(MP_EXC_TYPE_ERROR, 1, "classified failure");
        return -1;
    }
    if (strcmp(src, "raise ValueError(\"bad\")") == 0) {
        set_error(MP_EXC_VALUE_ERROR, 1, "ValueError: bad");
        return -1;
    }
    if (strcmp(src, "raise TypeError(\"bad\")") == 0) {
        set_error(MP_EXC_TYPE_ERROR, 1, "TypeError: bad");
        return -1;
    }
    if (strcmp(src, "print(1)") == 0) {
        out_add("1\r\n", 3);
        return 0;
    }
    if (strncmp(src, "if 1:", 5) == 0) {
        out_add("block\r\n", 7);
        return 0;
    }
    return 0;
}

MpValue mp_eval_source(const char *src)
{
    g_eval_calls++;
    if (strcmp(src, "1+1") == 0) {
        return mk_int(2);
    }
    if (strcmp(src, "print(\"hi\")") == 0) {
        out_add("hi\r\n", 4);
        return mk_none();
    }
    if (strcmp(src, "1/0") == 0) {
        set_error(MP_EXC_ZERO_DIVISION_ERROR, 1, "division by zero");
        return mk_none();
    }
    return mk_none();
}

/* ------------------------------------------------------------------------- */
/* The friendly entry point parses once and echoes single expressions. */
MpValue mp_repl_source(const char *src)
{
    struct MpNode *node = mp_parse(src);
    if (mp_parse_error[0]) mp_error = 1;
    else if (node && node->kind != N_ASSIGN) return mp_eval_source(src);
    else mp_exec_source(src);
    return mk_none();
}

static void check_isp(uint8_t *state, const char *bytes, int expected)
{
    int requests = 0;
    while (*bytes) requests += hal_isp_feed(state, (uint8_t)*bytes++);
    checks++;
    if (requests != expected) {
        fprintf(stderr, "FAIL: ISP detection, expected %d got %d\n", expected, requests);
        failures++;
    }
}

int main(void)
{
    uint8_t isp = 0;
    check_isp(&isp, "@@STC", 0);
    check_isp(&isp, "ISP#", 1);
    check_isp(&isp, "\x01w(b'@STCISP#')\x04", 0);
    check_isp(&isp, "\x05" "A\x01w(b'@STC", 0);
    check_isp(&isp, "ISP#')\x04\x03@STCISP#", 0);
    check_isp(&isp, "\x02@STCISP#", 1);

    /* Banner. */
    mp_repl_init();
    out_reset();
    mp_repl_banner();
    check_exact("banner",
        "\r\nSTC32G144K246 MicroPython-compatible firmware v" MP_FIRMWARE_VERSION "\r\n"
        "Type Python statements, e.g. print('hello').\r\n");

    /* 1) Friendly: print("hi") is an expression returning None. */
    mp_repl_init();
    out_reset();
    feed_str("print(\"hi\")\r");
    check_exact("friendly print(hi)", "print(\"hi\")\r\nhi\r\n>>> ");

    /* Friendly: expression result repr, CRLF handled once. */
    out_reset();
    feed_str("1+1\r\n");
    check_exact("friendly expr CRLF", "1+1\r\n2\r\n>>> ");

    /* Friendly: syntax error from parser. */
    mp_repl_init();
    out_reset();
    feed_str("syntaxbad\r");
    check_contains("friendly syntax traceback",
        "Traceback (most recent call last):\r\n"
        "  File \"<stdin>\", line 1\r\n"
        "SyntaxError: invalid syntax\r\n>>> ");

    /* Friendly: runtime error from expression evaluation uses classification. */
    mp_repl_init();
    out_reset();
    feed_str("1/0\r");
    check_contains("friendly runtime traceback",
        "Traceback (most recent call last):\r\n"
        "  File \"<stdin>\", line 1\r\n"
        "ZeroDivisionError: division by zero\r\n>>> ");

    /* Friendly: classified runtime error (NameError). */
    mp_repl_init();
    out_reset();
    feed_str("missing\r");
    check_exact("friendly name error",
        "missing\r\n"
        "Traceback (most recent call last):\r\n"
        "  File \"<stdin>\", line 1\r\n"
        "NameError: name 'missing' is not defined\r\n>>> ");

    /* Friendly: classified error whose message does not spell the type. */
    mp_repl_init();
    out_reset();
    feed_str("typeboom\r");
    check_exact("friendly classified type",
        "typeboom\r\n"
        "Traceback (most recent call last):\r\n"
        "  File \"<stdin>\", line 1\r\n"
        "TypeError: classified failure\r\n>>> ");

    /* Friendly: explicit raise keeps its exception class without duplication. */
    mp_repl_init();
    out_reset();
    feed_str("raise ValueError(\"bad\")\r");
    check_exact("friendly explicit raise",
        "raise ValueError(\"bad\")\r\n"
        "Traceback (most recent call last):\r\n"
        "  File \"<stdin>\", line 1\r\n"
        "ValueError: bad\r\n>>> ");
    check_int("friendly error type cleared", mp_exc_type, MP_EXC_NONE);

    /* Friendly: statement executes via mp_exec_source, no result. */
    mp_repl_init();
    out_reset();
    feed_str("x=1\r");
    check_exact("friendly stmt", "x=1\r\n>>> ");
    check_int("friendly stmt exec calls", g_exec_calls > 0, 1);
    if (strcmp(g_last_src, "x=1") != 0) {
        failures++;
        fprintf(stderr, "FAIL: friendly last_src = \"%s\"\n", g_last_src);
    }
    checks++;

    /* Friendly: comment-only line just prompts. */
    mp_repl_init();
    out_reset();
    feed_str("# comment\r");
    check_exact("friendly comment", "# comment\r\n>>> ");

    /* Friendly: backspace editing. */
    mp_repl_init();
    out_reset();
    feed_str("1+2");
    mp_repl_feed(0x08);
    feed_str("1\r");
    check_exact("friendly backspace", "1+2\b \b1\r\n2\r\n>>> ");

    /* Friendly: blank line just prompts. */
    mp_repl_init();
    out_reset();
    feed_str("\r");
    check_exact("friendly blank", "\r\n>>> ");

    /* Friendly Ctrl-C cancels partial line. */
    mp_repl_init();
    out_reset();
    feed_str("abc");
    mp_repl_feed(0x03);
    check_exact("friendly ctrl-c partial", "abc\r\n>>> ");
    out_reset();
    feed_str("1+1\r");
    check_exact("friendly after ctrl-c", "1+1\r\n2\r\n>>> ");

    /* Friendly Ctrl-D on non-empty line is ignored. */
    mp_repl_init();
    out_reset();
    g_soft_resets = 0;
    feed_str("ab");
    mp_repl_feed(0x04);
    check_exact("ctrl-d non-empty ignored", "ab");
    check_int("ctrl-d non-empty no reset", g_soft_resets, 0);

    /* Friendly Ctrl-D on empty line soft reboots + banner + prompt. */
    mp_repl_init();
    out_reset();
    g_soft_resets = 0;
    mp_repl_feed(0x04);
    check_int("ctrl-d soft reset count", g_soft_resets, 1);
    check_contains("ctrl-d soft reboot text", "\r\nsoft reboot\r\n");
    check_contains("ctrl-d banner",
        "STC32G144K246 MicroPython-compatible firmware v" MP_FIRMWARE_VERSION "\r\n"
        "Type Python statements, e.g. print('hello').\r\n>>> ");

    /* Friendly block mode. */
    mp_repl_init();
    out_reset();
    g_exec_calls = 0;
    g_last_src[0] = '\0';
    feed_str("if 1:\r");
    feed_str("x = 2\r\n");
    feed_str("\r");
    check_contains("block prompt", "... ");
    check_contains("block exec output", "block\r\n>>> ");
    if (strcmp(g_last_src, "if 1:\nx = 2\n") != 0) {
        failures++;
        fprintf(stderr, "FAIL: block last_src = \"%s\"\n", g_last_src);
    }
    checks++;

    /* Block Ctrl-C cancels. */
    mp_repl_init();
    out_reset();
    g_exec_calls = 0;
    feed_str("if 1:\r");
    out_reset();
    feed_str("x = 2");
    mp_repl_feed(0x03);
    check_exact("block ctrl-c cancel", "x = 2\r\n>>> ");
    check_int("block cancel no exec", g_exec_calls, 0);

    /* 2) Raw REPL entry. */
    mp_repl_init();
    out_reset();
    mp_repl_feed(0x01);
    check_exact("raw enter", "raw REPL; CTRL-B to exit\r\n>");

    /* 3) Empty Ctrl-D while raw: soft reboot and stay raw. */
    g_soft_resets = 0;
    out_reset();
    mp_repl_feed(0x04);
    check_exact("raw soft reboot",
        "soft reboot\r\nraw REPL; CTRL-B to exit\r\n>");
    check_int("raw soft reboot count", g_soft_resets, 1);

    /* 4) Raw execute success. */
    out_reset();
    g_last_src[0] = '\0';
    feed_str("print(1)");
    mp_repl_feed(0x04);
    check_exact_n("raw exec success", "OK1\r\n\x04\x04>", 8);
    if (strcmp(g_last_src, "print(1)") != 0) {
        failures++;
        fprintf(stderr, "FAIL: raw exec last_src = \"%s\"\n", g_last_src);
    }
    checks++;

    /* Raw execute runtime error. */
    out_reset();
    feed_str("boom");
    mp_repl_feed(0x04);
    check_exact("raw exec error",
        "OK\x04"
        "Traceback (most recent call last):\r\n"
        "  File \"<stdin>\", line 1\r\n"
        "RuntimeError: boom happened\r\n"
        "\x04>");

    /* Raw execute errors also use the actual exception class. */
    out_reset();
    feed_str("missing");
    mp_repl_feed(0x04);
    check_exact("raw exec name error",
        "OK\x04"
        "Traceback (most recent call last):\r\n"
        "  File \"<stdin>\", line 1\r\n"
        "NameError: name 'missing' is not defined\r\n"
        "\x04>");

    out_reset();
    feed_str("1/0");
    mp_repl_feed(0x04);
    check_exact("raw exec zero division",
        "OK\x04"
        "Traceback (most recent call last):\r\n"
        "  File \"<stdin>\", line 1\r\n"
        "ZeroDivisionError: division by zero\r\n"
        "\x04>");

    out_reset();
    feed_str("raise ValueError(\"bad\")");
    mp_repl_feed(0x04);
    check_exact("raw exec explicit raise",
        "OK\x04"
        "Traceback (most recent call last):\r\n"
        "  File \"<stdin>\", line 1\r\n"
        "ValueError: bad\r\n"
        "\x04>");

    /* 5) Raw-paste probe and framing. */
    mp_repl_init();
    out_reset();
    g_exec_calls = 0;
    g_last_src[0] = '\0';
    mp_repl_feed(0x01);
    mp_repl_feed(0x05);
    mp_repl_feed('A');
    mp_repl_feed(0x01);
    feed_str("print(1)");
    mp_repl_feed(0x04);
    {
        static const char exp_protocol[] =
            "raw REPL; CTRL-B to exit\r\n>"
            "R\x01\x80\x00\x01"
            "\x04" "1\r\n" "\x04\x04>";
        check_exact_n("raw paste full protocol", exp_protocol,
                      sizeof(exp_protocol) - 1u);
    }
    check_int("raw paste exec calls", g_exec_calls, 1);
    if (strcmp(g_last_src, "print(1)") != 0) {
        failures++;
        fprintf(stderr, "FAIL: raw paste last_src = \"%s\"\n", g_last_src);
    }
    checks++;

    /* Raw-paste probe byte-by-byte returns R\x01 + window size + 0x01. */
    out_reset();
    mp_repl_feed(0x05);
    mp_repl_feed('A');
    mp_repl_feed(0x01);
    check_exact_n("raw paste probe", "R\x01\x80\x00\x01", 5);
    /* Finish this paste with empty source. */
    out_reset();
    mp_repl_feed(0x04);
    check_exact_n("raw paste empty", "\x04\x04\x04>", 4);

    /* Raw-paste runtime error: ack, empty stdout, traceback, stderr end, >. */
    out_reset();
    mp_repl_feed(0x05);
    mp_repl_feed('A');
    mp_repl_feed(0x01);
    out_reset();
    feed_str("boom");
    mp_repl_feed(0x04);
    check_exact("raw paste exec error",
        "\x04\x04"
        "Traceback (most recent call last):\r\n"
        "  File \"<stdin>\", line 1\r\n"
        "RuntimeError: boom happened\r\n"
        "\x04>");

    /* Raw-paste uncaught exceptions use the classified exception name. */
    out_reset();
    mp_repl_feed(0x05);
    mp_repl_feed('A');
    mp_repl_feed(0x01);
    out_reset();
    feed_str("missing");
    mp_repl_feed(0x04);
    check_exact("raw paste name error",
        "\x04\x04"
        "Traceback (most recent call last):\r\n"
        "  File \"<stdin>\", line 1\r\n"
        "NameError: name 'missing' is not defined\r\n"
        "\x04>");

    /* Raw-paste preserves CR/LF/tab source bytes and returns to raw REPL. */
    out_reset();
    mp_repl_feed(0x05);
    mp_repl_feed('A');
    mp_repl_feed(0x01);
    out_reset();
    g_last_src[0] = '\0';
    feed_str("if 1:\r\n\tx = 2\r\n");
    mp_repl_feed(0x04);
    check_exact("raw paste multiline",
        "\x04" "block\r\n" "\x04\x04>");
    if (strcmp(g_last_src, "if 1:\r\n\tx = 2\r\n") != 0) {
        failures++;
        fprintf(stderr, "FAIL: raw paste multiline src = \"%s\"\n",
                g_last_src);
    }
    checks++;

    /* Raw-paste flow control: one 0x01 token per 128 bytes accepted. */
    out_reset();
    mp_repl_feed(0x05);
    mp_repl_feed('A');
    mp_repl_feed(0x01);
    out_reset();
    {
        int i;
        g_last_src[0] = '\0';
        for (i = 0; i < 300; i++) {
            mp_repl_feed((uint8_t)'a');
        }
        mp_repl_feed(0x04);
    }
    check_exact_n("raw paste flow control",
        "\x01\x01" "\x04" "\x04" "\x04>", 6);
    check_int("raw paste flow src len", (long)strlen(g_last_src), 300);
    {
        size_t i;
        int all_a = 1;
        for (i = 0; i < 300; i++) {
            if (g_last_src[i] != 'a') {
                all_a = 0;
            }
        }
        check_int("raw paste flow src bytes", all_a, 1);
    }

    /* Standard raw REPL still works after a raw-paste transaction. */
    out_reset();
    feed_str("print(1)");
    mp_repl_feed(0x04);
    check_exact_n("raw after paste", "OK1\r\n\x04\x04>", 8);

    /* Raw Ctrl-A re-announces raw REPL. */
    out_reset();
    mp_repl_feed(0x01);
    check_exact("raw ctrl-a", "raw REPL; CTRL-B to exit\r\n>");

    /* Raw Ctrl-C discards pending source silently, then works normally. */
    out_reset();
    feed_str("print(1)");
    mp_repl_feed(0x03);
    check_exact("raw ctrl-c silent", "");
    feed_str("print(1)");
    mp_repl_feed(0x04);
    check_exact_n("raw after ctrl-c", "OK1\r\n\x04\x04>", 8);

    /* Raw Ctrl-C while interrupt is pending / set during exec. */
    out_reset();
    mp_interrupt = 1;
    feed_str("print(1)");
    mp_repl_feed(0x04);
    check_int("raw clears interrupt", mp_interrupt, 0);
    check_exact_n("raw interrupt exec", "OK1\r\n\x04\x04>", 8);

    /* 6) Ctrl-B returns to friendly REPL. */
    out_reset();
    feed_str("\r");
    mp_repl_feed(0x02);
    check_exact("raw exit ctrl-b", "\r\n>>> ");
    out_reset();
    feed_str("1+1\r");
    check_exact("friendly after raw exit", "1+1\r\n2\r\n>>> ");

    /* Raw overflow (source > 8191 bytes) reports "source too large". */
    mp_repl_init();
    mp_repl_feed(0x01);
    out_reset();
    {
        int i;
        g_exec_calls = 0;
        for (i = 0; i < 8200; i++) {
            mp_repl_feed((uint8_t)'a');
        }
        mp_repl_feed(0x04);
    }
    check_contains("raw overflow error",
        "OK\x04"
        "Traceback (most recent call last):\r\n"
        "  File \"<stdin>\", line 1\r\n"
        "RuntimeError: source too large\r\n"
        "\x04>");
    check_int("raw overflow no exec", g_exec_calls, 0);

    /* Raw-paste overflow (source > 8191 bytes) reports "source too large". */
    mp_repl_init();
    mp_repl_feed(0x01);
    mp_repl_feed(0x05);
    mp_repl_feed('A');
    mp_repl_feed(0x01);
    out_reset();
    {
        int i;
        g_exec_calls = 0;
        for (i = 0; i < 8200; i++) {
            mp_repl_feed((uint8_t)'a');
        }
        mp_repl_feed(0x04);
    }
    check_contains("raw paste overflow error",
        "\x04\x04"
        "Traceback (most recent call last):\r\n"
        "  File \"<stdin>\", line 1\r\n"
        "RuntimeError: source too large\r\n"
        "\x04>");
    check_int("raw paste overflow no exec", g_exec_calls, 0);

    /* Raw-paste Ctrl-C cancels paste without executing and returns to raw. */
    mp_repl_init();
    mp_repl_feed(0x01);
    mp_repl_feed(0x05);
    mp_repl_feed('A');
    mp_repl_feed(0x01);
    out_reset();
    g_exec_calls = 0;
    feed_str("print(1)");
    mp_repl_feed(0x03);
    check_exact("raw paste ctrl-c silent", "");
    check_int("raw paste ctrl-c no exec", g_exec_calls, 0);
    out_reset();
    feed_str("print(1)");
    mp_repl_feed(0x04);
    check_exact_n("raw after paste ctrl-c", "OK1\r\n\x04\x04>", 8);

    /* Raw-paste Ctrl-B discards paste and exits raw REPL. */
    mp_repl_init();
    mp_repl_feed(0x01);
    mp_repl_feed(0x05);
    mp_repl_feed('A');
    mp_repl_feed(0x01);
    out_reset();
    feed_str("print(1)");
    mp_repl_feed(0x02);
    check_exact("raw paste ctrl-b exit", "\r\n>>> ");
    out_reset();
    feed_str("1+1\r");
    check_exact("friendly after paste ctrl-b", "1+1\r\n2\r\n>>> ");

    /* Raw-paste Ctrl-A aborts paste and re-announces raw REPL. */
    mp_repl_init();
    mp_repl_feed(0x01);
    mp_repl_feed(0x05);
    mp_repl_feed('A');
    mp_repl_feed(0x01);
    out_reset();
    feed_str("abc");
    mp_repl_feed(0x01);
    check_exact("raw paste ctrl-a", "raw REPL; CTRL-B to exit\r\n>");

    /* Raw Ctrl-A from friendly with leading CR like mpremote sends. */
    mp_repl_init();
    out_reset();
    feed_str("\r\x03");
    out_reset();
    feed_str("\r\x01");
    check_contains("mpremote enter raw tail",
        "raw REPL; CTRL-B to exit\r\n>");

    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
