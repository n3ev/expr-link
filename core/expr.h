/*
 * expr.h - bounded-memory arithmetic expression evaluator.
 *
 * Grammar (informal, highest precedence last):
 *   expr    := sum
 *   sum     := product (('+' | '-') product)*          left-assoc
 *   product := unary (('*' | '/') unary)*              left-assoc
 *   unary   := ('+' | '-') unary | power
 *   power   := primary ('^' unary)?                    right-assoc
 *   primary := number | constant | func '(' expr ')' | '(' expr ')'
 *
 *   functions: sqrt abs sin cos tan ln log exp      constants: pi e
 *
 * Unary minus binds looser than '^', so -2^2 == -4 (same as maths notation and
 * Python's -2**2).
 *
 * Implementation: Dijkstra's shunting-yard with two fixed-size stacks that
 * live in the caller's stack frame. No recursion, no heap, worst-case memory
 * is known at compile time.
 */
#ifndef EXPR_H
#define EXPR_H

#include <stddef.h>
#include <stdint.h>
#include "num.h"

#define EXPR_MAX_LEN     120u  /* longest accepted expression, in bytes */
#define EXPR_STACK_DEPTH 40u   /* operator / operand stack depth */

typedef enum {
    EXPR_OK = 0,
    EXPR_ERR_EMPTY,          /* nothing but whitespace */
    EXPR_ERR_SYNTAX,         /* token in a place it cannot appear */
    EXPR_ERR_BAD_CHAR,       /* character that is never valid */
    EXPR_ERR_BAD_NUMBER,     /* malformed numeric literal, e.g. "1e" */
    EXPR_ERR_UNKNOWN_NAME,   /* identifier that is not a function/constant */
    EXPR_ERR_EXPECT_PAREN,   /* function name not followed by '(' */
    EXPR_ERR_UNBALANCED,     /* missing '(' or ')' */
    EXPR_ERR_DIV_ZERO,
    EXPR_ERR_DOMAIN,         /* sqrt(-1), ln(0), (-8)^0.5 ... */
    EXPR_ERR_OVERFLOW,       /* result or literal not representable */
    EXPR_ERR_TOO_LONG,       /* longer than EXPR_MAX_LEN */
    EXPR_ERR_TOO_COMPLEX,    /* nesting deeper than EXPR_STACK_DEPTH */
    EXPR_STATUS_COUNT
} expr_status_t;

typedef struct {
    expr_status_t status;
    num_t value;   /* valid only when status == EXPR_OK */
    uint8_t pos;   /* 0-based index of the offending character on error */
} expr_result_t;

/* Evaluate `len` bytes starting at `src`. `src` need not be NUL-terminated. */
expr_result_t expr_eval(const char *src, size_t len);

/* Short human-readable message for a status code. Never returns NULL. */
const char *expr_strerror(expr_status_t status);

#endif
