/*
 * AST definitions for the STC32G MicroPython-compatible runtime.
 *
 * All nodes and strings live in the AST arena and are released together by
 * mp_soft_reset() / mp_arena_reset(). Runtime objects never point into the
 * arena except MpFunc.def (valid until soft reset).
 */
#ifndef MP_AST_H
#define MP_AST_H

#include "mpy.h"

/* Operators */
enum {
    OP_ADD = 1,
    OP_SUB,
    OP_MUL,
    OP_DIV,
    OP_FLOORDIV,
    OP_MOD,
    OP_POW,
    OP_BITAND,
    OP_BITOR,
    OP_BITXOR,
    OP_SHL,
    OP_SHR,
    OP_EQ,
    OP_NE,
    OP_LT,
    OP_LE,
    OP_GT,
    OP_GE,
    OP_IN,
    OP_NOT_IN,
    OP_IS,
    OP_IS_NOT,
    OP_AND,
    OP_OR,
    OP_NOT,
    OP_NEG,
    OP_POS,
    OP_INVERT
};

/* Node kinds */
enum {
    /* expressions */
    N_INT = 1,
    N_FLOAT,
    N_STR,
    N_BOOL,
    N_NONE,
    N_NAME,
    N_LIST,
    N_TUPLE,
    N_DICT,
    N_UNARY,
    N_BINARY,
    N_BOOLOP,
    N_COMPARE,
    N_CALL,
    N_ATTR,
    N_SUB,
    N_SLICE,
    N_TERNARY,

    /* statements */
    N_ASSIGN,
    N_IF,
    N_WHILE,
    N_FOR,
    N_BREAK,
    N_CONTINUE,
    N_PASS,
    N_RETURN,
    N_DEF,
    N_GLOBAL,
    N_IMPORT,
    N_FROM_IMPORT,
    N_TRY,
    N_EXCEPT,
    N_RAISE,
    N_ASSERT,
    N_DEL,

    /* internal */
    N_KWARG,

    /* extensions (kept last so existing node kind values stay stable) */
    N_BYTES,
    N_WITH
};

/*
 * Runtime exception type identifiers.  mp_error.c classifies runtime
 * errors (set through mp_error_set) into one of these and stores it in
 * mp_exc_type; explicit raise/assert use mp_exc_set().
 */
enum {
    MP_EXC_NONE = 0,
    MP_EXC_EXCEPTION,
    MP_EXC_VALUE_ERROR,
    MP_EXC_TYPE_ERROR,
    MP_EXC_NAME_ERROR,
    MP_EXC_ZERO_DIVISION_ERROR,
    MP_EXC_INDEX_ERROR,
    MP_EXC_KEY_ERROR,
    MP_EXC_ASSERTION_ERROR,
    MP_EXC_RUNTIME_ERROR,
    MP_EXC_ATTRIBUTE_ERROR,
    MP_EXC_SYNTAX_ERROR,
    MP_EXC_IMPORT_ERROR,
    MP_EXC_MEMORY_ERROR,
    MP_EXC_OVERFLOW_ERROR,
    MP_EXC_KEYBOARD_INTERRUPT,
    MP_EXC_OS_ERROR
};

extern uint8_t mp_exc_type;
uint8_t     mp_exc_lookup(const char *name);
const char *mp_exc_name(uint8_t type);
const char *mp_exc_value_of(uint8_t type, const char *full_msg);
void        mp_exc_set(uint8_t type, uint16_t line, const char *msg);
void        mp_exc_restore(uint8_t type, uint16_t line, const char *full_msg);

/* Global variable deletion (implemented in mp_obj.c; used by eval del). */
int         mp_global_del(const char *name);

/*
 * Generic node layout.
 *
 * Every node has:
 *   kind, op, line, next, value, a, b, c, d, name, names, as_names, nnames, slen
 *
 * Common conventions:
 *   Statement lists are singly linked through `next` (last -> NULL).
 *   Statement nodes do not use `next` for anything else.
 *
 * Expression nodes:
 *   N_INT/N_BOOL   : value.i
 *   N_FLOAT        : value.f
 *   N_STR          : value.s (NUL-terminated), slen
 *   N_BYTES        : value.s (raw bytes, may contain NUL), slen
 *   N_NAME         : name
 *   N_LIST/N_TUPLE : a = linked list of element expressions (via next)
 *   N_DICT         : a = linked list of alternating key/value expressions:
 *                    key->next = value, value->next = next key
 *   N_UNARY        : op, a = operand
 *   N_BINARY       : op, a = left, b = right
 *   N_BOOLOP       : op (OP_AND/OP_OR), a = left, b = right
 *   N_COMPARE      : op (OP_EQ..OP_IS_NOT), a = left, b = right
 *   N_CALL         : a = callee, b = linked list of args; keyword args are
 *                    N_KWARG nodes (name = keyword, a = expression)
 *   N_ATTR         : a = object, name = attribute name
 *   N_SUB          : a = object, b = index expression
 *   N_SLICE        : a = object, b = start or NULL, c = stop or NULL,
 *                    d = step or NULL
 *   N_TERNARY      : a = condition, b = then expression, c = else expression
 *
 * Statements:
 *   N_ASSIGN       : a = target, b = value, op = 0 for '=', otherwise
 *                    OP_ADD/OP_SUB/... for augmented assignment
 *   N_IF           : a = condition, b = then body, c = else body (or NULL or
 *                    another N_IF for elif)
 *   N_WHILE        : a = condition, b = body
 *   N_FOR          : name = target variable name when the target is a simple
 *                    name (else NULL), a = iterable, b = body, d = target
 *                    expression (N_NAME, N_TUPLE, N_LIST or N_SUB; N_TUPLE /
 *                    N_LIST represent unpacking targets)
 *   N_BREAK/N_CONTINUE/N_PASS : no fields
 *   N_RETURN       : a = expression or NULL
 *   N_DEF          : name = function name, names/nnames = parameter names,
 *                    defaults = linked list of default value expressions for
 *                    the trailing parameters, b = body
 *   N_GLOBAL       : names/nnames = declared global names
 *   N_IMPORT       : one node per module: name = module name,
 *                    as_names[0] = alias (NULL if none; as_names may be NULL).
 *                    Parser emits a linked chain if multiple modules.
 *   N_FROM_IMPORT  : name = module name, names/nnames = imported names,
 *                    as_names = aliases (same length; NULL entries allowed)
 *   N_TRY          : a = try body, b = linked list of N_EXCEPT handler nodes,
 *                    c = else body or NULL, d = finally body or NULL
 *   N_EXCEPT       : a = exception type expression (N_NAME/N_TUPLE/N_ATTR)
 *                    or NULL for bare 'except:', name = bound variable from
 *                    'as name' or NULL, b = handler body
 *   N_RAISE        : a = exception expression or NULL for bare re-raise
 *   N_ASSERT       : a = condition expression, b = message expression or NULL
 *   N_DEL          : a = target expression (N_NAME, N_SUB, N_ATTR, N_TUPLE
 *                    or N_LIST for 'del a, b' / nested targets)
 *   N_WITH         : a = context manager expression, name = optional 'as'
 *                    binding, b = body
 */
typedef struct MpNode {
    uint8_t          kind;
    uint8_t          op;
    uint16_t         line;
    struct MpNode   *next;

    union {
        mp_int_t i;
        float    f;
        char    *s;
    } value;

    struct MpNode   *a;
    struct MpNode   *b;
    struct MpNode   *c;
    struct MpNode   *d;

    char            *name;      /* identifier / attribute / etc. */
    char           **names;     /* array of strings */
    char           **as_names;  /* optional aliases for imports */
    struct MpNode   *defaults;  /* N_DEF: default value expressions */
    uint16_t         nnames;
    uint16_t         slen;
} MpNode;

#endif /* MP_AST_H */
