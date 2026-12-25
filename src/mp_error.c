/*
 * Runtime error and exception state.
 *
 * The first error wins: mp_error_set() keeps the original message and line
 * until mp_error_clear() is called. mp_interrupt is owned by the runtime /
 * console and is deliberately not cleared here.
 *
 * mp_exc_type holds the exception class of the current runtime error.  It is
 * derived from the error message by classify_msg() when an error is set via
 * mp_error_set()/mp_error_set2(), or set explicitly by mp_exc_set() for
 * Python raise / assert.  The parser/evaluator's try/except machinery
 * snapshots and restores this state.
 */
#include "mpy.h"
#include "mp_ast.h"
#include "mp_vfs.h"

#define MP_MESSAGE(symbol, text) const char symbol[] = text;
#include "mp_messages.def"
#undef MP_MESSAGE

uint8_t  mp_error;
char     mp_error_msg[96];
uint16_t mp_error_line;
volatile uint8_t mp_interrupt;
uint8_t  mp_exc_type;

/* ------------------------------------------------------------------------- */
/* Small string helpers (no libc dependency)                                 */
/* ------------------------------------------------------------------------- */
static int str_same(const char *a, const char *b)
{
    if (a == NULL || b == NULL) {
        return 0;
    }
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static int str_starts(const char *s, const char *pre)
{
    if (s == NULL || pre == NULL) {
        return 0;
    }
    while (*pre != '\0') {
        if (*s != *pre) {
            return 0;
        }
        s++;
        pre++;
    }
    return 1;
}

static int str_has(const char *s, const char *sub)
{
    const char *p;

    if (s == NULL || sub == NULL) {
        return 0;
    }
    if (*sub == '\0') {
        return 1;
    }
    for (p = s; *p != '\0'; p++) {
        if (str_starts(p, sub)) {
            return 1;
        }
    }
    return 0;
}

/* Append src to dst[pos] without exceeding limit bytes; returns new pos.
 * Callers terminate dst themselves so the individual copy rules of each
 * public error API stay unchanged. */
static uint16_t str_append(char *dst, uint16_t pos, uint16_t limit,
                           const char *src)
{
    if (src == NULL) {
        return pos;
    }
    while (pos < limit && *src != '\0') {
        dst[pos] = *src;
        pos++;
        src++;
    }
    return pos;
}

/* ------------------------------------------------------------------------- */
/* Exception class table                                                     */
/* ------------------------------------------------------------------------- */
typedef struct ExcNameEnt {
    const char *name;
    uint8_t     type;
} ExcNameEnt;

static const ExcNameEnt exc_names[] = {
    { "Exception",          MP_EXC_EXCEPTION },
    { "BaseException",      MP_EXC_EXCEPTION },
    { "ValueError",         MP_EXC_VALUE_ERROR },
    { "TypeError",          MP_EXC_TYPE_ERROR },
    { "NameError",          MP_EXC_NAME_ERROR },
    { "ZeroDivisionError",  MP_EXC_ZERO_DIVISION_ERROR },
    { "IndexError",         MP_EXC_INDEX_ERROR },
    { "KeyError",           MP_EXC_KEY_ERROR },
    { "AssertionError",     MP_EXC_ASSERTION_ERROR },
    { "RuntimeError",       MP_EXC_RUNTIME_ERROR },
    { "AttributeError",     MP_EXC_ATTRIBUTE_ERROR },
    { "SyntaxError",        MP_EXC_SYNTAX_ERROR },
    { "ImportError",        MP_EXC_IMPORT_ERROR },
    { "MemoryError",        MP_EXC_MEMORY_ERROR },
    { "OverflowError",      MP_EXC_OVERFLOW_ERROR },
    { "KeyboardInterrupt",  MP_EXC_KEYBOARD_INTERRUPT },
    { "OSError",            MP_EXC_OS_ERROR },
    { "IOError",            MP_EXC_OS_ERROR }
};

uint8_t mp_exc_lookup(const char *name)
{
    uint16_t i;
    uint16_t n = (uint16_t)(sizeof(exc_names) / sizeof(exc_names[0]));

    if (name == NULL) {
        return MP_EXC_NONE;
    }
    for (i = 0; i < n; i++) {
        if (str_same(exc_names[i].name, name)) {
            return exc_names[i].type;
        }
    }
    return MP_EXC_NONE;
}

const char *mp_exc_name(uint8_t type)
{
    uint16_t i;
    uint16_t n = (uint16_t)(sizeof(exc_names) / sizeof(exc_names[0]));

    /* "Exception" is listed before its "BaseException" alias so the first
     * matching entry gives the canonical name. */
    for (i = 0; i < n; i++) {
        if (exc_names[i].type == type) {
            return exc_names[i].name;
        }
    }
    return "RuntimeError";
}

/* Return the bare exception value inside a formatted message.  Messages for
 * explicit exceptions are stored as "TypeName: value" (or "TypeName" when
 * empty), while runtime errors keep their original text. */
const char *mp_exc_value_of(uint8_t type, const char *full_msg)
{
    const char *name;
    uint16_t k;
    uint16_t j;

    if (full_msg == NULL) {
        return "";
    }
    name = mp_exc_name(type);
    k = 0;
    while (name[k] != '\0') {
        k++;
    }
    if (k == 0u) {
        return full_msg;
    }
    j = 0;
    while (j < k && full_msg[j] == name[j]) {
        j++;
    }
    if (j == k) {
        if (full_msg[k] == ':') {
            if (full_msg[k + 1u] == ' ') {
                return full_msg + k + 2u;
            }
            return full_msg + k + 1u;
        }
        if (full_msg[k] == '\0') {
            return "";
        }
    }
    return full_msg;
}

/* ------------------------------------------------------------------------- */
/* Runtime error message classification                                      */
/* ------------------------------------------------------------------------- */
/* Each rule stores a pattern and a packed tag: low 7 bits hold the MP_EXC_*
 * type, bit 7 selects substring matching (otherwise prefix matching).
 * Rules are evaluated in table order; the original if/else order is kept
 * exactly, with the msg_math_domain_error rule appended last so it cannot
 * change the classification of any message matched by a legacy rule. */
#define RULE_SUBSTR_BIT 0x80u
#define RULE_TYPE_MASK  0x7Fu
#define RULE_PFX(t)     ((uint8_t)(t))
#define RULE_SUB(t)     ((uint8_t)((t) | RULE_SUBSTR_BIT))

typedef struct ClassRule {
    const char *pat;
    uint8_t     tag;
} ClassRule;

static const ClassRule class_rules[] = {
    { "KeyboardInterrupt",                 RULE_PFX(MP_EXC_KEYBOARD_INTERRUPT) },

    /* SyntaxError */
    { "syntax error",                      RULE_PFX(MP_EXC_SYNTAX_ERROR) },
    { "SyntaxError",                       RULE_PFX(MP_EXC_SYNTAX_ERROR) },
    { msg_invalid_syntax,                  RULE_PFX(MP_EXC_SYNTAX_ERROR) },
    { msg_unexpected_indent,               RULE_PFX(MP_EXC_SYNTAX_ERROR) },
    { msg_unexpected_character,            RULE_PFX(MP_EXC_SYNTAX_ERROR) },
    { msg_unterminated_string,             RULE_PFX(MP_EXC_SYNTAX_ERROR) },
    { "unindent does not match",           RULE_PFX(MP_EXC_SYNTAX_ERROR) },
    { "too many indentation",              RULE_PFX(MP_EXC_SYNTAX_ERROR) },
    { msg_invalid_number,                  RULE_PFX(MP_EXC_SYNTAX_ERROR) },
    { msg_integer_out_of_range,            RULE_PFX(MP_EXC_SYNTAX_ERROR) },
    { msg_number_out_of_range,             RULE_PFX(MP_EXC_SYNTAX_ERROR) },
    { msg_invalid_escape_sequence,         RULE_PFX(MP_EXC_SYNTAX_ERROR) },
    { msg_expected_an_indented_block,      RULE_PFX(MP_EXC_SYNTAX_ERROR) },
    { msg_except_last,                     RULE_PFX(MP_EXC_SYNTAX_ERROR) },
    { msg_except_or_finally,               RULE_PFX(MP_EXC_SYNTAX_ERROR) },

    { "KeyError",                          RULE_PFX(MP_EXC_KEY_ERROR) },

    { "AssertionError",                    RULE_PFX(MP_EXC_ASSERTION_ERROR) },
    { "assertion",                         RULE_SUB(MP_EXC_ASSERTION_ERROR) },

    { msg_division_by_zero,                RULE_SUB(MP_EXC_ZERO_DIVISION_ERROR) },
    { "0.0 cannot be raised",              RULE_PFX(MP_EXC_ZERO_DIVISION_ERROR) },

    { "is not defined",                    RULE_SUB(MP_EXC_NAME_ERROR) },

    { "has no attribute",                  RULE_SUB(MP_EXC_ATTRIBUTE_ERROR) },
    { "delete attribute",                  RULE_SUB(MP_EXC_ATTRIBUTE_ERROR) },

    { "no module named",                   RULE_SUB(MP_EXC_IMPORT_ERROR) },
    { msg_out_of_memory,                   RULE_SUB(MP_EXC_MEMORY_ERROR) },

    /* ValueError rules that must run before the generic range check */
    { msg_chr_range,                       RULE_PFX(MP_EXC_VALUE_ERROR) },

    { "out of range",                      RULE_SUB(MP_EXC_INDEX_ERROR) },
    { msg_pop_from_empty_list,             RULE_PFX(MP_EXC_INDEX_ERROR) },

    /* ValueError */
    { msg_invalid_int,                     RULE_PFX(MP_EXC_VALUE_ERROR) },
    { msg_invalid_float,                   RULE_PFX(MP_EXC_VALUE_ERROR) },
    { msg_cannot_convert_to_str,           RULE_PFX(MP_EXC_VALUE_ERROR) },
    { msg_range_step_zero,                 RULE_PFX(MP_EXC_VALUE_ERROR) },
    { msg_arg_is_an_empty_sequence,        RULE_PFX(MP_EXC_VALUE_ERROR) },
    { msg_value_not_in_list,               RULE_PFX(MP_EXC_VALUE_ERROR) },
    { "not in list",                       RULE_SUB(MP_EXC_VALUE_ERROR) },
    { msg_substring_not_found,             RULE_PFX(MP_EXC_VALUE_ERROR) },
    { msg_empty_separator,                 RULE_PFX(MP_EXC_VALUE_ERROR) },
    { msg_invalid_shift_count,             RULE_PFX(MP_EXC_VALUE_ERROR) },
    { "wrong number of values",            RULE_SUB(MP_EXC_VALUE_ERROR) },
    { msg_unpack_failed,                   RULE_PFX(MP_EXC_VALUE_ERROR) },

    { "too large",                         RULE_SUB(MP_EXC_OVERFLOW_ERROR) },
    { "too long",                          RULE_SUB(MP_EXC_OVERFLOW_ERROR) },
    { msg_invalid_int_target,              RULE_PFX(MP_EXC_OVERFLOW_ERROR) },
    { msg_invalid_float_target,            RULE_PFX(MP_EXC_OVERFLOW_ERROR) },

    /* TypeError */
    { "unsupported operand types",         RULE_PFX(MP_EXC_TYPE_ERROR) },
    { msg_unsupported_unary_operator,      RULE_PFX(MP_EXC_TYPE_ERROR) },
    { msg_unsupported_binary_operator,     RULE_PFX(MP_EXC_TYPE_ERROR) },
    { msg_unsupported_exponent,            RULE_PFX(MP_EXC_TYPE_ERROR) },
    { msg_unsupported_type_for_sum,        RULE_PFX(MP_EXC_TYPE_ERROR) },
    { "bad operand type",                  RULE_PFX(MP_EXC_TYPE_ERROR) },
    { msg_bitwise_ints,                    RULE_PFX(MP_EXC_TYPE_ERROR) },
    { msg_object_is_not_callable,          RULE_PFX(MP_EXC_TYPE_ERROR) },
    { msg_object_is_not_iterable,          RULE_PFX(MP_EXC_TYPE_ERROR) },
    { msg_argument_is_not_iterable,        RULE_PFX(MP_EXC_TYPE_ERROR) },
    { msg_object_is_not_subscriptable,     RULE_PFX(MP_EXC_TYPE_ERROR) },
    { msg_object_is_not_sliceable,         RULE_PFX(MP_EXC_TYPE_ERROR) },
    { msg_object_has_no_len,               RULE_PFX(MP_EXC_TYPE_ERROR) },
    { "has no len()",                      RULE_SUB(MP_EXC_TYPE_ERROR) },
    { "does not support item assignment",  RULE_SUB(MP_EXC_TYPE_ERROR) },
    { "does not support item deletion",    RULE_SUB(MP_EXC_TYPE_ERROR) },
    { msg_cannot_unpack_non_sequence,      RULE_PFX(MP_EXC_TYPE_ERROR) },
    { "must be integers",                  RULE_SUB(MP_EXC_TYPE_ERROR) },
    { "expected ",                         RULE_PFX(MP_EXC_TYPE_ERROR) },
    { msg_must_be_str,                     RULE_PFX(MP_EXC_TYPE_ERROR) },
    { msg_sep_must_be_str,                 RULE_PFX(MP_EXC_TYPE_ERROR) },
    { msg_end_must_be_str,                 RULE_PFX(MP_EXC_TYPE_ERROR) },
    { msg_strip_arg,                       RULE_PFX(MP_EXC_TYPE_ERROR) },
    { msg_invalid_dict_item,               RULE_PFX(MP_EXC_TYPE_ERROR) },
    { msg_invalid_dict,                    RULE_PFX(MP_EXC_TYPE_ERROR) },
    { "expects",                           RULE_SUB(MP_EXC_TYPE_ERROR) },
    { msg_round_type,                      RULE_PFX(MP_EXC_TYPE_ERROR) },
    { msg_sequence_item_expected_str,      RULE_PFX(MP_EXC_TYPE_ERROR) },
    { msg_unexpected_keyword_argument,     RULE_PFX(MP_EXC_TYPE_ERROR) },
    { msg_not_enough_arguments,            RULE_PFX(MP_EXC_TYPE_ERROR) },
    { msg_too_many_arguments,              RULE_PFX(MP_EXC_TYPE_ERROR) },
    { "missing required argument",         RULE_PFX(MP_EXC_TYPE_ERROR) },
    { "multiple values for argument",      RULE_PFX(MP_EXC_TYPE_ERROR) },
    { "function takes",                    RULE_PFX(MP_EXC_TYPE_ERROR) },
    { msg_cannot_convert_to_int,           RULE_PFX(MP_EXC_TYPE_ERROR) },
    { msg_cannot_convert_to_float,         RULE_PFX(MP_EXC_TYPE_ERROR) },
    { msg_unorderable_types,               RULE_PFX(MP_EXC_TYPE_ERROR) },
    { msg_invalid_comparison_target,       RULE_PFX(MP_EXC_TYPE_ERROR) },
    { msg_invalid_self,                    RULE_PFX(MP_EXC_TYPE_ERROR) },

    /* Appended after all legacy rules: only previously-unmatched messages
     * containing this text change classification. */
    { msg_math_domain_error,               RULE_SUB(MP_EXC_VALUE_ERROR) }
};

/* Classify a legacy runtime error message into an exception type.  Default
 * is RuntimeError so that catching Exception/RuntimeError works for all
 * existing error paths. */
static uint8_t classify_msg(const char *msg)
{
    const ClassRule *r;
    uint16_t i;
    uint16_t n = (uint16_t)(sizeof(class_rules) / sizeof(class_rules[0]));

    if (msg == NULL) {
        return MP_EXC_RUNTIME_ERROR;
    }
    for (i = 0; i < n; i++) {
        r = &class_rules[i];
        if ((r->tag & RULE_SUBSTR_BIT) != 0) {
            if (str_has(msg, r->pat)) {
                return (uint8_t)(r->tag & RULE_TYPE_MASK);
            }
        } else if (str_starts(msg, r->pat)) {
            return (uint8_t)(r->tag & RULE_TYPE_MASK);
        }
    }
    return MP_EXC_RUNTIME_ERROR;
}

/* ------------------------------------------------------------------------- */
/* Public API                                                                */
/* ------------------------------------------------------------------------- */
void mp_error_clear(void)
{
    mp_error = 0;
    mp_error_msg[0] = '\0';
    mp_error_line = 0;
    mp_exc_type = MP_EXC_NONE;
}

void mp_error_set(const char *msg)
{
    uint16_t i = 0;

    if (mp_error) {
        return;
    }
    if (msg != NULL) {
        i = str_append(mp_error_msg, i, 95u, msg);
    }
    mp_error_msg[i] = '\0';
    mp_exc_type = classify_msg(mp_error_msg);
    mp_error = 1;
}

void mp_error_set2(const char *a, const char *b)
{
    uint16_t i = 0;

    if (mp_error) {
        return;
    }
    if (a != NULL) {
        i = str_append(mp_error_msg, i, 95u, a);
    }
    if (b != NULL) {
        i = str_append(mp_error_msg, i, 95u, b);
    }
    mp_error_msg[i] = '\0';
    mp_exc_type = classify_msg(mp_error_msg);
    mp_error = 1;
}

void mp_error_set_line(uint16_t line, const char *msg)
{
    if (!mp_error || mp_error_line == 0) {
        mp_error_line = line;
    }
    mp_error_set(msg);
}

/* Set an explicit Python exception: type, line and bare message value. */
void mp_exc_set(uint8_t type, uint16_t line, const char *msg)
{
    const char *name;
    uint16_t i = 0;

    if (mp_error) {
        return;
    }
    if (type == MP_EXC_NONE) {
        type = MP_EXC_RUNTIME_ERROR;
    }
    mp_exc_type = type;
    name = mp_exc_name(type);
    i = str_append(mp_error_msg, i, 95u, name);
    if (msg != NULL && msg[0] != '\0') {
        if (i < 94u) {
            mp_error_msg[i++] = ':';
        }
        if (i < 94u) {
            mp_error_msg[i++] = ' ';
        }
        i = str_append(mp_error_msg, i, 95u, msg);
    }
    mp_error_msg[i] = '\0';
    mp_error_line = line;
    mp_error = 1;
}

#if MP_ENABLE_VFS
/* Include the symbolic name for host tools that translate remote OSErrors. */
MpValue mp_os_error(int err)
{
    const char *msg;
    switch (err) {
    case 2:  msg = "[Errno 2] ENOENT"; break;
    case 9:  msg = "[Errno 9] EBADF"; break;
    case 12: msg = "[Errno 12] ENOMEM"; break;
    case 13: msg = "[Errno 13] EACCES"; break;
    case 16: msg = "[Errno 16] EBUSY"; break;
    case 17: msg = "[Errno 17] EEXIST"; break;
    case 20: msg = "[Errno 20] ENOTDIR"; break;
    case 21: msg = "[Errno 21] EISDIR"; break;
    case 22: msg = "[Errno 22] EINVAL"; break;
    case 24: msg = "[Errno 24] EMFILE"; break;
    case 27: msg = "[Errno 27] EFBIG"; break;
    case 28: msg = "[Errno 28] ENOSPC"; break;
    case 30: msg = "[Errno 30] EROFS"; break;
    case 36: msg = "[Errno 36] ENAMETOOLONG"; break;
    case 39: msg = "[Errno 39] ENOTEMPTY"; break;
    default: msg = "[Errno 5] EIO"; break;
    }
    mp_exc_set(MP_EXC_OS_ERROR, 0u, msg);
    return mp_none();
}
#endif

/* The handler owns an immutable copy of the exception text. Extract its
 * errno from that copy, so nested handlers cannot overwrite an earlier e. */
int mp_oserror_attr(MpValue v, const char *name, MpValue *out)
{
    const char *p = ((MpStr *)v.u.p)->buf;
    mp_int_t err = 0;
    uint8_t numeric, prefix = str_starts(p, "[Errno ");
    if (prefix) p += 7;
    numeric = *p >= '0' && *p <= '9';
    while (*p >= '0' && *p <= '9' && err < 1000000L) {
        err = err * 10L + (*p++ - '0');
    }
    if (*p != (prefix ? ']' : '\0')) numeric = 0;
    if (str_same(name, "errno")) {
        if (numeric) *out = mp_int(err);
        else *out = mp_none();
    } else if (str_same(name, "args")) {
        uint16_t count = ((MpStr *)v.u.p)->len ? 1u : 0u;
        *out = mp_tuple_new(count);
        if (count && out->type == MP_TUPLE) {
            MpTuple *tp = (MpTuple *)out->u.p;
            if (numeric) tp->items[0] = mp_int(err);
            else tp->items[0] = mp_str_cstr(((MpStr *)v.u.p)->buf);
        }
    } else return 0;
    return 1;
}

/* Restore a previously snapshotted exception (bare raise / pending
 * exception after finally).  The message is already fully formatted. */
void mp_exc_restore(uint8_t type, uint16_t line, const char *full_msg)
{
    uint16_t i = 0;

    mp_exc_type = (type == MP_EXC_NONE) ? MP_EXC_RUNTIME_ERROR : type;
    if (full_msg != NULL) {
        i = str_append(mp_error_msg, i, 95u, full_msg);
    }
    mp_error_msg[i] = '\0';
    mp_error_line = line;
    mp_error = 1;
}