/*
 * Portable REPL for the STC32G MicroPython-compatible firmware.
 *
 * Implements:
 *   - Friendly interactive REPL with line editing, block continuation and
 *     paste mode (Ctrl-E).
 *   - MicroPython raw REPL protocol compatible with mpremote:
 *       Ctrl-A            enter raw REPL  -> "raw REPL; CTRL-B to exit\r\n>"
 *       Ctrl-D (empty)    soft reboot    -> "soft reboot\r\n" + raw banner
 *       Ctrl-D (source)   execute        -> "OK" + stdout + 0x04 + stderr
 *                                            + 0x04 + ">"
 *       Ctrl-B            exit raw       -> friendly prompt
 *       Ctrl-A in raw     re-announce raw REPL
 *       0x05 'A' 0x01     raw-paste probe -> "R\x01" + 16-bit LE window size
 *                                            + initial flow-control "0x01"
 *       raw-paste data    source bytes, flow-control "0x01" per window
 *       Ctrl-D in paste   end of data -> "0x04" ack, execute, stdout,
 *                           "0x04", stderr, "0x04", ">"
 *
 * Raw-paste follows MicroPython's protocol: the response to code sent in
 * raw-paste mode is 0x04 + stdout + 0x04 + stderr + 0x04 + ">" (no "OK",
 * which is only part of the standard raw REPL response).
 *
 * All buffers are static (XRAM large model), no stdio/malloc/64-bit math.
 */
#include <stdint.h>
#include <stddef.h>

#include "mpy.h"
#include "mp_ast.h"
#include "mp_hal.h"
#include "mp_repl.h"

#define REPL_SRC_SIZE   8192u
#define REPL_SRC_MAX    (REPL_SRC_SIZE - 1u)   /* reserve NUL */
#define REPL_LINE_SIZE  512u
#define REPL_LINE_MAX   (REPL_LINE_SIZE - 1u)

#define REPL_ST_FRIENDLY 0u
#define REPL_ST_BLOCK    1u
#define REPL_ST_RAW      2u
#define REPL_ST_PASTE    3u   /* raw-paste mode inside raw REPL */

/* Raw REPL sub-states used to detect the 0x05 'A' 0x01 probe. */
#define REPL_RAW_NORMAL  0u
#define REPL_RAW_GOT_05  1u
#define REPL_RAW_GOT_05A 2u

/* Flow-control window increment advertised in raw-paste mode. */
#define REPL_PASTE_WINDOW_SIZE 128u

static char src_buf[REPL_SRC_SIZE];    /* raw / paste / block source */
static char line_buf[REPL_LINE_SIZE];  /* friendly line editor */
static uint16_t src_len;
static uint16_t line_len;
static uint8_t repl_state;
static uint8_t raw_sub;
static uint8_t src_overflow;
static uint8_t banner_shown;
static uint8_t last_was_cr;
static uint16_t paste_window_remain;

static void repl_enter_raw(void);

/* ------------------------------------------------------------------------- */
/* Small output helpers                                                      */
/* ------------------------------------------------------------------------- */
static void repl_write(const char *s)
{
    uint16_t n = 0;
    while (s[n] != '\0') {
        n++;
    }
    if (n != 0) {
        mp_hal_write(s, n);
    }
}

static void repl_write_char(char c)
{
    mp_hal_write(&c, 1);
}

static void repl_write_u16(uint16_t v)
{
    char buf[6];
    char tmp[5];
    uint8_t n = 0;
    uint8_t t = 0;

    if (v == 0) {
        buf[n++] = '0';
    } else {
        while (v != 0 && t < 5) {
            tmp[t++] = (char)('0' + (v % 10u));
            v = (uint16_t)(v / 10u);
        }
        while (t > 0) {
            buf[n++] = tmp[--t];
        }
    }
    mp_hal_write(buf, n);
}

static uint8_t repl_starts_with(const char *s, const char *prefix)
{
    while (*prefix != '\0') {
        if (*s != *prefix) {
            return 0;
        }
        s++;
        prefix++;
    }
    return 1;
}

/* ------------------------------------------------------------------------- */
/* Error handling                                                            */
/* ------------------------------------------------------------------------- */
static void repl_clear_error(void)
{
    mp_error_clear();
    mp_parse_error[0] = '\0';
    mp_parse_errline = 0;
}

static void repl_emit_traceback(const char *label, const char *msg,
                                uint16_t line)
{
    repl_write("Traceback (most recent call last):\r\n  File \"<stdin>\", line ");
    repl_write_u16(line == 0 ? 1 : line);
    repl_write("\r\n");

    if (repl_starts_with(msg, label)) {
        repl_write(msg);
    } else {
        repl_write(label);
        repl_write(": ");
        if (msg[0] != '\0') {
            repl_write(msg);
        } else {
            repl_write("error");
        }
    }
    repl_write("\r\n");
}

/* Print current mp_error state as a traceback and clear all error state. */
static void repl_print_error(void)
{
    if (!mp_error) return;
    if (mp_parse_error[0] && (mp_exc_type == MP_EXC_SYNTAX_ERROR ||
                              mp_exc_type == MP_EXC_NONE)) {
        repl_emit_traceback("SyntaxError", mp_parse_error, mp_parse_errline);
    } else {
        const char *label = mp_exc_name(mp_exc_type);
        repl_emit_traceback(label, mp_error_msg, mp_error_line);
    }
    repl_clear_error();
}

/* ------------------------------------------------------------------------- */
/* Friendly helper scans                                                     */
/* ------------------------------------------------------------------------- */
/* Return length of the code part of s[0..len) with any trailing comment
 * stripped. Simple quote tracking (single/double, backslash escapes). */
static uint16_t repl_code_len(const char *s, uint16_t len)
{
    uint16_t i;
    char quote = 0;

    for (i = 0; i < len; i++) {
        char ch = s[i];
        if (quote != 0) {
            if (ch == '\\') {
                i++;
                continue;
            }
            if (ch == quote) {
                quote = 0;
            }
        } else {
            if (ch == '\'' || ch == '"') {
                quote = ch;
            } else if (ch == '#') {
                return i;
            }
        }
    }
    return len;
}

static uint8_t repl_line_has_code(void)
{
    uint16_t clen = repl_code_len(line_buf, line_len);
    uint16_t i;

    for (i = 0; i < clen; i++) {
        char ch = line_buf[i];
        if (ch != ' ' && ch != '\t') {
            return 1;
        }
    }
    return 0;
}

static uint8_t repl_line_is_blank(void)
{
    uint16_t i;

    for (i = 0; i < line_len; i++) {
        char ch = line_buf[i];
        if (ch != ' ' && ch != '\t') {
            return 0;
        }
    }
    return 1;
}

static uint8_t repl_line_ends_colon(void)
{
    uint16_t clen = repl_code_len(line_buf, line_len);

    while (clen > 0) {
        char ch = line_buf[clen - 1];
        if (ch != ' ' && ch != '\t' && ch != '\r') {
            break;
        }
        clen--;
    }
    return (clen > 0 && line_buf[clen - 1] == ':') ? 1u : 0u;
}

/* Append line_buf + '\n' to src_buf. Returns 0 on overflow. */
static uint8_t repl_block_append_line(void)
{
    if ((uint16_t)(src_len + line_len + 1u) > (uint16_t)REPL_SRC_MAX) {
        return 0;
    }
    {
        uint16_t i;
        for (i = 0; i < line_len; i++) {
            src_buf[src_len++] = line_buf[i];
        }
    }
    src_buf[src_len++] = '\n';
    return 1;
}

/* ------------------------------------------------------------------------- */
/* Friendly mode execution                                                   */
/* ------------------------------------------------------------------------- */
static void repl_exec_friendly_line(void)
{
    MpValue val;
    line_buf[line_len] = '\0';
    repl_clear_error();
    mp_interrupt = 0;
    val = mp_repl_source(line_buf);
    if (mp_error) {
        repl_print_error();
    } else if (val.type != MP_NONE) {
        MpValue repr = mp_to_repr(val);
        if (mp_error) {
            repl_print_error();
        } else if (repr.type == MP_STR) {
            MpStr *s = (MpStr *)repr.u.p;
            mp_hal_write(s->buf, s->len);
            repl_write("\r\n");
        }
        mp_release(repr);
    }
    mp_release(val);
    mp_interrupt = 0;
    repl_clear_error();
    repl_write(">>> ");
}

static void repl_exec_block(void)
{
    src_buf[src_len] = '\0';
    repl_clear_error();
    mp_interrupt = 0;
    mp_exec_source(src_buf);
    if (mp_error) {
        repl_print_error();
    }
    mp_interrupt = 0;
    repl_clear_error();
    src_len = 0;
    src_overflow = 0;
    repl_state = REPL_ST_FRIENDLY;
    repl_write(">>> ");
}

static void repl_friendly_newline(void)
{
    line_buf[line_len] = '\0';

    if (repl_state == REPL_ST_BLOCK) {
        if (repl_line_is_blank()) {
            repl_exec_block();
        } else if (!repl_block_append_line()) {
            src_len = 0;
            src_overflow = 0;
            repl_state = REPL_ST_FRIENDLY;
            repl_emit_traceback("RuntimeError", "source too large", 1);
            repl_write(">>> ");
        } else {
            repl_write("... ");
        }
        return;
    }

    /* Normal friendly line. */
    if (!repl_line_has_code()) {
        repl_write(">>> ");
        return;
    }
    if (repl_line_ends_colon()) {
        src_len = 0;
        src_overflow = 0;
        if (!repl_block_append_line()) {
            repl_state = REPL_ST_FRIENDLY;
            repl_emit_traceback("RuntimeError", "source too large", 1);
            repl_write(">>> ");
        } else {
            repl_state = REPL_ST_BLOCK;
            repl_write("... ");
        }
        return;
    }
    repl_exec_friendly_line();
}

static void repl_soft_reboot_friendly(void)
{
    repl_write("\r\nsoft reboot\r\n");
    mp_soft_reset();
    mp_interrupt = 0;
    repl_state = REPL_ST_FRIENDLY;
    raw_sub = REPL_RAW_NORMAL;
    line_len = 0;
    src_len = 0;
    src_overflow = 0;
    paste_window_remain = 0;
    last_was_cr = 0;
    banner_shown = 0;
    mp_repl_banner();
    repl_write(">>> ");
}

static void repl_feed_friendly(uint8_t c)
{
    /* Suppress LF that immediately follows CR (CRLF terminals). */
    if (c == '\n' && last_was_cr) {
        last_was_cr = 0;
        return;
    }
    last_was_cr = (c == '\r') ? 1u : 0u;

    switch (c) {
    case 0x03: /* Ctrl-C: cancel current line/block */
        line_len = 0;
        src_len = 0;
        src_overflow = 0;
        repl_state = REPL_ST_FRIENDLY;
        last_was_cr = 0;
        repl_write("\r\n>>> ");
        return;

    case 0x04: /* Ctrl-D: soft reboot on empty line */
        if (line_len == 0) {
            repl_soft_reboot_friendly();
        }
        return;

    case 0x01: /* Ctrl-A: enter raw REPL */
        repl_enter_raw();
        return;

    case 0x02: /* Ctrl-B: ignored in friendly mode */
        return;

    case 0x08: /* Backspace */
    case 0x7F:
        if (line_len > 0) {
            line_len--;
            repl_write("\b \b");
        }
        return;

    case '\t':
        if (line_len < REPL_LINE_MAX) {
            line_buf[line_len++] = ' ';
            repl_write(" ");
        }
        return;

    case '\r':
    case '\n':
        repl_write("\r\n");
        repl_friendly_newline();
        line_len = 0;
        return;

    default:
        if (c >= 0x20 && c <= 0x7E) {
            if (line_len < REPL_LINE_MAX) {
                line_buf[line_len++] = (char)c;
                repl_write_char((char)c);
            }
        }
        /* Other control characters are ignored. */
        return;
    }
}

/* ------------------------------------------------------------------------- */
/* Raw REPL                                                                  */
/* ------------------------------------------------------------------------- */
static void repl_write_raw_banner(void)
{
    repl_write("raw REPL; CTRL-B to exit\r\n>");
}

static void repl_enter_raw(void)
{
    repl_state = REPL_ST_RAW;
    raw_sub = REPL_RAW_NORMAL;
    line_len = 0;
    src_len = 0;
    src_overflow = 0;
    paste_window_remain = 0;
    last_was_cr = 0;
    repl_write_raw_banner();
}

static void repl_exit_raw(void)
{
    repl_state = REPL_ST_FRIENDLY;
    raw_sub = REPL_RAW_NORMAL;
    line_len = 0;
    src_len = 0;
    src_overflow = 0;
    paste_window_remain = 0;
    last_was_cr = 0;
    repl_write("\r\n>>> ");
}

static void repl_raw_append(uint8_t c)
{
    if (src_len < REPL_SRC_MAX) {
        src_buf[src_len++] = (char)c;
    } else {
        src_overflow = 1;
    }
}

static void repl_raw_execute(void)
{
    uint8_t overflow = src_overflow;

    if (src_len == 0) {
        /* Empty buffer + Ctrl-D: soft reboot while staying in raw mode. */
        repl_write("soft reboot\r\n");
        mp_soft_reset();
        mp_interrupt = 0;
        repl_state = REPL_ST_RAW;
        raw_sub = REPL_RAW_NORMAL;
        line_len = 0;
        src_len = 0;
        src_overflow = 0;
        paste_window_remain = 0;
        last_was_cr = 0;
        repl_write_raw_banner();
        return;
    }

    repl_write("OK");

    if (overflow) {
        repl_write_char(0x04);
        repl_emit_traceback("RuntimeError", "source too large", 1);
        repl_write_char(0x04);
        repl_write(">");
    } else {
        src_buf[src_len] = '\0';
        repl_clear_error();
        mp_interrupt = 0;
        mp_exec_source(src_buf);
        repl_write_char(0x04);
        if (mp_error) {
            repl_print_error();
        }
        repl_write_char(0x04);
        repl_write(">");
        mp_interrupt = 0;
    }

    repl_clear_error();
    src_len = 0;
    src_overflow = 0;
    raw_sub = REPL_RAW_NORMAL;
}

#if MP_ENABLE_REPL_PASTE
/* ------------------------------------------------------------------------- */
/* Raw-paste mode                                                            */
/* ------------------------------------------------------------------------- */
static void repl_enter_raw_paste(void)
{
    raw_sub = REPL_RAW_NORMAL;
    src_len = 0;
    src_overflow = 0;
    paste_window_remain = (uint16_t)REPL_PASTE_WINDOW_SIZE;
    repl_state = REPL_ST_PASTE;

    /* Capability response, 16-bit little-endian window increment, and one
     * explicit initial window token (matches MicroPython's example). */
    repl_write_char('R');
    repl_write_char(0x01);
    repl_write_char((char)(REPL_PASTE_WINDOW_SIZE & 0xFFu));
    repl_write_char((char)((REPL_PASTE_WINDOW_SIZE >> 8) & 0xFFu));
    repl_write_char(0x01);
}

/* Consume one byte of the flow-control window; grant a new window when the
 * current one is exhausted. */
static void repl_paste_take_credit(void)
{
    if (paste_window_remain != 0) {
        paste_window_remain--;
    }
    if (paste_window_remain == 0) {
        paste_window_remain = (uint16_t)REPL_PASTE_WINDOW_SIZE;
        repl_write_char(0x01);
    }
}

static void repl_paste_finish(void)
{
    uint8_t overflow = src_overflow;

    repl_state = REPL_ST_RAW;
    raw_sub = REPL_RAW_NORMAL;
    paste_window_remain = 0;

    /* Acknowledge end-of-data. The device then runs the source and emits
     * stdout + 0x04 + stderr + 0x04 + ">", matching raw-paste framing. */
    repl_write_char(0x04);

    if (overflow) {
        repl_write_char(0x04);
        repl_emit_traceback("RuntimeError", "source too large", 1);
    } else {
        src_buf[src_len] = '\0';
        repl_clear_error();
        mp_interrupt = 0;
        mp_exec_source(src_buf);
        repl_write_char(0x04);
        if (mp_error) {
            repl_print_error();
        }
        mp_interrupt = 0;
    }

    repl_write_char(0x04);
    repl_write(">");

    repl_clear_error();
    src_len = 0;
    src_overflow = 0;
}

static void repl_handle_paste_byte(uint8_t c)
{
    switch (c) {
    case 0x04: /* Ctrl-D: end of data, execute */
        repl_paste_finish();
        return;

    case 0x02: /* Ctrl-B: cancel paste and exit raw REPL */
        repl_exit_raw();
        return;

    case 0x03: /* Ctrl-C: discard pending source, back to raw REPL */
        src_len = 0;
        src_overflow = 0;
        paste_window_remain = 0;
        repl_state = REPL_ST_RAW;
        raw_sub = REPL_RAW_NORMAL;
        return;

    case 0x01: /* Ctrl-A: discard paste and re-announce raw REPL */
        src_len = 0;
        src_overflow = 0;
        paste_window_remain = 0;
        repl_state = REPL_ST_RAW;
        raw_sub = REPL_RAW_NORMAL;
        repl_write_raw_banner();
        return;

    default:
        break;
    }

    /* Every received data byte consumes one unit of window credit. */
    repl_paste_take_credit();

    if (c == '\r' || c == '\n' || c == '\t' ||
        (c >= 0x20 && c != 0x7F)) {
        repl_raw_append(c);
    }
}
#endif /* MP_ENABLE_REPL_PASTE */

static void repl_raw_handle_byte(uint8_t c)
{
    switch (c) {
    case 0x04: /* Ctrl-D: execute */
        repl_raw_execute();
        return;

    case 0x02: /* Ctrl-B: exit raw REPL to friendly */
        repl_exit_raw();
        return;

    case 0x03: /* Ctrl-C: discard pending source silently */
        src_len = 0;
        src_overflow = 0;
        raw_sub = REPL_RAW_NORMAL;
        return;

    case 0x01: /* Ctrl-A: re-announce raw REPL */
        src_len = 0;
        src_overflow = 0;
        raw_sub = REPL_RAW_NORMAL;
        repl_write_raw_banner();
        return;

    case '\r':
    case '\n':
    case '\t':
        repl_raw_append(c);
        return;

    default:
        if (c >= 0x20 && c != 0x7F) {
            repl_raw_append(c);
        }
        return;
    }
}

static void repl_feed_raw(uint8_t c)
{
    if (raw_sub == REPL_RAW_GOT_05) {
        if (c == 'A') {
            raw_sub = REPL_RAW_GOT_05A;
            return;
        }
        raw_sub = REPL_RAW_NORMAL;
        if (c == 0x05) {
            raw_sub = REPL_RAW_GOT_05;
            return;
        }
        repl_raw_handle_byte(c);
        return;
    }

    if (raw_sub == REPL_RAW_GOT_05A) {
        if (c == 0x01) {
#if MP_ENABLE_REPL_PASTE
            /* Recognised raw-paste probe; enter flow-controlled paste mode. */
            repl_enter_raw_paste();
#else
            /* Probe understood but raw-paste compiled out. */
            raw_sub = REPL_RAW_NORMAL;
            src_len = 0;
            src_overflow = 0;
            repl_write_char('R');
            repl_write_char('\0');
#endif
            return;
        }
        raw_sub = REPL_RAW_NORMAL;
        if (c == 0x05) {
            raw_sub = REPL_RAW_GOT_05;
            return;
        }
        repl_raw_handle_byte(c);
        return;
    }

    if (c == 0x05) {
        raw_sub = REPL_RAW_GOT_05;
        return;
    }
    repl_raw_handle_byte(c);
}

/* ------------------------------------------------------------------------- */
/* Public API                                                                */
/* ------------------------------------------------------------------------- */
void mp_repl_init(void)
{
    repl_state = REPL_ST_FRIENDLY;
    raw_sub = REPL_RAW_NORMAL;
    src_len = 0;
    line_len = 0;
    src_overflow = 0;
    paste_window_remain = 0;
    banner_shown = 0;
    last_was_cr = 0;
    src_buf[0] = '\0';
    line_buf[0] = '\0';
}

void mp_repl_banner(void)
{
    repl_write("\r\nSTC32G144K246 MicroPython-compatible firmware v" MP_FIRMWARE_VERSION "\r\n"
               "Type Python statements, e.g. print('hello').\r\n");
    banner_shown = 1;
}

void mp_repl_feed(uint8_t c)
{
    switch (repl_state) {
    case REPL_ST_RAW:
        repl_feed_raw(c);
        break;
#if MP_ENABLE_REPL_PASTE
    case REPL_ST_PASTE:
        repl_handle_paste_byte(c);
        break;
#endif
    case REPL_ST_FRIENDLY:
    case REPL_ST_BLOCK:
    default:
        if (repl_state != REPL_ST_FRIENDLY && repl_state != REPL_ST_BLOCK) {
            repl_state = REPL_ST_FRIENDLY;
        }
        repl_feed_friendly(c);
        break;
    }
}

void mp_repl_run(void)
{
    if (!banner_shown) {
        mp_repl_banner();
    }
    if (repl_state == REPL_ST_BLOCK) {
        repl_write("... ");
    } else {
        repl_write(">>> ");
    }

    for (;;) {
        int c = mp_hal_read_byte();
        if (c >= 0) {
            mp_repl_feed((uint8_t)c);
        }
    }
}
