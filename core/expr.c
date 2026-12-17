/*
 * expr.c - shunting-yard evaluator with fixed-size stacks.
 *
 * Operators are applied as soon as precedence allows (two-stack form), so no
 * RPN queue is built: memory is two arrays of EXPR_STACK_DEPTH entries.
 *
 * Every arithmetic result is checked; the evaluator never returns inf/nan with
 * status EXPR_OK.
 */
#include "expr.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#ifdef __AVR__
#define STR_TO_NUM(s, e) strtod((s), (e)) /* double == float on AVR */
#else
#define STR_TO_NUM(s, e) strtof((s), (e))
#endif

#define NUM_LITERAL_MAX 40u  /* longest numeric literal we will convert */
#define IDENT_MAX 8u

typedef enum {
    OP_LPAREN = 0,
    OP_ADD,
    OP_SUB,
    OP_MUL,
    OP_DIV,
    OP_NEG,
    OP_POW,
    OP_FN_FIRST,
    OP_FN_SQRT = OP_FN_FIRST,
    OP_FN_ABS,
    OP_FN_SIN,
    OP_FN_COS,
    OP_FN_TAN,
    OP_FN_LN,
    OP_FN_LOG,
    OP_FN_EXP,
} op_t;

typedef struct {
    uint8_t op;
    uint8_t pos;
} op_entry_t;

typedef struct {
    num_t vals[EXPR_STACK_DEPTH];
    op_entry_t ops[EXPR_STACK_DEPTH];
    uint8_t nv;
    uint8_t no;
} eval_ctx_t;

typedef struct {
    char name[IDENT_MAX];
    uint8_t op; /* function op, or 0xFF for constants */
    num_t value;
} name_entry_t;

static const name_entry_t k_names[] = {
    {"sqrt", OP_FN_SQRT, 0}, {"abs", OP_FN_ABS, 0}, {"sin", OP_FN_SIN, 0},
    {"cos", OP_FN_COS, 0},   {"tan", OP_FN_TAN, 0}, {"ln", OP_FN_LN, 0},
    {"log", OP_FN_LOG, 0},   {"exp", OP_FN_EXP, 0}, {"pi", 0xFF, NUM_PI},
    {"e", 0xFF, NUM_E},
};

static bool is_digit(char c) { return c >= '0' && c <= '9'; }
static bool is_alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static bool is_space(char c) { return c == ' ' || c == '\t'; }
static char lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c; }
static bool is_fn(uint8_t op) { return op >= OP_FN_FIRST; }

static uint8_t precedence(uint8_t op)
{
    switch (op) {
    case OP_ADD: case OP_SUB: return 1;
    case OP_MUL: case OP_DIV: return 2;
    case OP_NEG: return 3;
    case OP_POW: return 4;
    default: return 0;
    }
}

static bool right_assoc(uint8_t op) { return op == OP_POW || op == OP_NEG; }

static expr_result_t make_err(expr_status_t st, size_t pos)
{
    expr_result_t r;
    r.status = st;
    r.value = 0;
    r.pos = (uint8_t)(pos > 255u ? 255u : pos);
    return r;
}

static bool push_val(eval_ctx_t *c, num_t v)
{
    if (c->nv >= EXPR_STACK_DEPTH) return false;
    c->vals[c->nv++] = v;
    return true;
}

static bool push_op(eval_ctx_t *c, uint8_t op, size_t pos)
{
    if (c->no >= EXPR_STACK_DEPTH) return false;
    c->ops[c->no].op = op;
    c->ops[c->no].pos = (uint8_t)pos;
    c->no++;
    return true;
}

/* avr-libc evaluates pow() as exp(y * ln(x)) in single precision, so on the
 * board 2^10 came out as 1023.999 even though every host test passed (glibc's
 * powf is correctly rounded). Integer exponents - by far the common case -
 * use square-and-multiply instead: exact whenever the result is representable,
 * a few ulp otherwise, and identical on every platform. */
#define POW_INT_LIMIT 1000000.0f

static num_t pow_int(num_t x, uint32_t e, bool negative)
{
    num_t r = 1.0f;
    while (e) {
        if (e & 1u) r *= x;
        e >>= 1;
        if (e) x *= x;
    }
    return negative ? 1.0f / r : r;
}

/* Pop the operator on top of the op stack and apply it to the value stack. */
static expr_status_t apply_top(eval_ctx_t *c)
{
    const uint8_t op = c->ops[--c->no].op;
    const bool unary = (op == OP_NEG) || is_fn(op);
    num_t a, b = 0, r;

    if (c->nv < (unary ? 1u : 2u)) return EXPR_ERR_SYNTAX; /* defensive */
    if (!unary) b = c->vals[--c->nv];
    a = c->vals[--c->nv];

    switch (op) {
    case OP_ADD: r = a + b; break;
    case OP_SUB: r = a - b; break;
    case OP_MUL: r = a * b; break;
    case OP_DIV:
        if (b == 0) return EXPR_ERR_DIV_ZERO;
        r = a / b;
        break;
    case OP_POW:
        if (a == 0 && b < 0) return EXPR_ERR_DIV_ZERO;
        if (a < 0 && NUM_FLOOR(b) != b) return EXPR_ERR_DOMAIN;
        if (NUM_FLOOR(b) == b && NUM_FABS(b) <= POW_INT_LIMIT)
            r = pow_int(a, (uint32_t)NUM_FABS(b), b < 0);
        else
            r = NUM_POW(a, b);
        break;
    case OP_NEG: r = -a; break;
    case OP_FN_SQRT:
        if (a < 0) return EXPR_ERR_DOMAIN;
        r = NUM_SQRT(a);
        break;
    case OP_FN_ABS: r = NUM_FABS(a); break;
    case OP_FN_SIN: r = NUM_SIN(a); break;
    case OP_FN_COS: r = NUM_COS(a); break;
    case OP_FN_TAN: r = NUM_TAN(a); break;
    case OP_FN_LN:
        if (a <= 0) return EXPR_ERR_DOMAIN;
        r = NUM_LN(a);
        break;
    case OP_FN_LOG:
        if (a <= 0) return EXPR_ERR_DOMAIN;
        r = NUM_LOG10(a);
        break;
    case OP_FN_EXP: r = NUM_EXP(a); break;
    default: return EXPR_ERR_SYNTAX;
    }
    if (!NUM_ISFINITE(r)) return EXPR_ERR_OVERFLOW;
    c->vals[c->nv++] = r; /* cannot overflow: we popped at least one */
    return EXPR_OK;
}

/* Scan a numeric literal starting at *i. On success advances *i. */
static expr_status_t scan_number(const char *s, size_t len, size_t *i, num_t *out)
{
    size_t p = *i, digits = 0;
    char buf[NUM_LITERAL_MAX + 1];

    while (p < len && is_digit(s[p])) { p++; digits++; }
    if (p < len && s[p] == '.') {
        p++;
        while (p < len && is_digit(s[p])) { p++; digits++; }
    }
    if (digits == 0) return EXPR_ERR_BAD_NUMBER; /* lone "." */
    if (p < len && (s[p] == 'e' || s[p] == 'E')) {
        size_t q = p + 1;
        if (q < len && (s[q] == '+' || s[q] == '-')) q++;
        if (q >= len || !is_digit(s[q])) return EXPR_ERR_BAD_NUMBER; /* "1e", "1e+" */
        while (q < len && is_digit(s[q])) q++;
        p = q;
    }
    if (p - *i > NUM_LITERAL_MAX) return EXPR_ERR_BAD_NUMBER;

    /* The token has been validated by hand, so strtof only ever sees plain
     * decimal text (it would otherwise accept "inf", "nan" and hex floats). */
    memcpy(buf, s + *i, p - *i);
    buf[p - *i] = '\0';
    *out = (num_t)STR_TO_NUM(buf, NULL);
    if (!NUM_ISFINITE(*out)) return EXPR_ERR_OVERFLOW;
    *i = p;
    return EXPR_OK;
}

static const name_entry_t *lookup_name(const char *s, size_t n)
{
    size_t k, j;
    if (n == 0 || n >= IDENT_MAX) return NULL;
    for (k = 0; k < sizeof k_names / sizeof k_names[0]; k++) {
        const char *name = k_names[k].name;
        for (j = 0; j < n; j++) {
            if (name[j] == '\0' || name[j] != lower(s[j])) break;
        }
        if (j == n && name[n] == '\0') return &k_names[k];
    }
    return NULL;
}

expr_result_t expr_eval(const char *src, size_t len)
{
    eval_ctx_t c;
    size_t i = 0;
    bool expect_operand = true;
    bool seen_token = false;
    expr_status_t st;
    expr_result_t res;

    c.nv = 0;
    c.no = 0;

    if (src == NULL) return make_err(EXPR_ERR_EMPTY, 0);
    if (len > EXPR_MAX_LEN) return make_err(EXPR_ERR_TOO_LONG, EXPR_MAX_LEN);

    while (i < len) {
        const char ch = src[i];
        if (is_space(ch)) { i++; continue; }
        seen_token = true;

        if (expect_operand) {
            if (is_digit(ch) || ch == '.') {
                num_t v;
                st = scan_number(src, len, &i, &v);
                if (st != EXPR_OK) return make_err(st, i);
                if (!push_val(&c, v)) return make_err(EXPR_ERR_TOO_COMPLEX, i);
                expect_operand = false;
            } else if (is_alpha(ch)) {
                const size_t start = i;
                const name_entry_t *ne;
                while (i < len && (is_alpha(src[i]) || is_digit(src[i]) || src[i] == '_')) i++;
                ne = lookup_name(src + start, i - start);
                if (ne == NULL) return make_err(EXPR_ERR_UNKNOWN_NAME, start);
                if (ne->op == 0xFF) {
                    if (!push_val(&c, ne->value)) return make_err(EXPR_ERR_TOO_COMPLEX, start);
                    expect_operand = false;
                } else {
                    while (i < len && is_space(src[i])) i++;
                    if (i >= len || src[i] != '(') return make_err(EXPR_ERR_EXPECT_PAREN, i);
                    if (!push_op(&c, ne->op, start) || !push_op(&c, OP_LPAREN, i))
                        return make_err(EXPR_ERR_TOO_COMPLEX, i);
                    i++;
                }
            } else if (ch == '(') {
                if (!push_op(&c, OP_LPAREN, i)) return make_err(EXPR_ERR_TOO_COMPLEX, i);
                i++;
            } else if (ch == '-') {
                if (!push_op(&c, OP_NEG, i)) return make_err(EXPR_ERR_TOO_COMPLEX, i);
                i++;
            } else if (ch == '+') {
                i++; /* unary plus is a no-op */
            } else if (ch == ')' || ch == '*' || ch == '/' || ch == '^') {
                return make_err(EXPR_ERR_SYNTAX, i);
            } else {
                return make_err(EXPR_ERR_BAD_CHAR, i);
            }
        } else {
            uint8_t op;
            switch (ch) {
            case '+': op = OP_ADD; break;
            case '-': op = OP_SUB; break;
            case '*': op = OP_MUL; break;
            case '/': op = OP_DIV; break;
            case '^': op = OP_POW; break;
            case ')': op = OP_LPAREN; break; /* marker: close paren */
            default:
                if (is_digit(ch) || ch == '.' || is_alpha(ch) || ch == '(')
                    return make_err(EXPR_ERR_SYNTAX, i); /* no implicit multiply */
                return make_err(EXPR_ERR_BAD_CHAR, i);
            }

            if (ch == ')') {
                for (;;) {
                    if (c.no == 0) return make_err(EXPR_ERR_UNBALANCED, i);
                    if (c.ops[c.no - 1].op == OP_LPAREN) break;
                    {
                        const uint8_t pos = c.ops[c.no - 1].pos;
                        st = apply_top(&c);
                        if (st != EXPR_OK) return make_err(st, pos);
                    }
                }
                c.no--; /* drop '(' */
                if (c.no > 0 && is_fn(c.ops[c.no - 1].op)) {
                    const uint8_t pos = c.ops[c.no - 1].pos;
                    st = apply_top(&c);
                    if (st != EXPR_OK) return make_err(st, pos);
                }
                i++;
                continue; /* still expecting an operator */
            }

            while (c.no > 0) {
                const uint8_t top = c.ops[c.no - 1].op;
                const uint8_t pt = precedence(top), pc = precedence(op);
                if (top == OP_LPAREN || is_fn(top)) break;
                if (pt > pc || (pt == pc && !right_assoc(op))) {
                    const uint8_t pos = c.ops[c.no - 1].pos;
                    st = apply_top(&c);
                    if (st != EXPR_OK) return make_err(st, pos);
                } else {
                    break;
                }
            }
            if (!push_op(&c, op, i)) return make_err(EXPR_ERR_TOO_COMPLEX, i);
            expect_operand = true;
            i++;
        }
    }

    if (!seen_token) return make_err(EXPR_ERR_EMPTY, 0);
    if (expect_operand) return make_err(EXPR_ERR_SYNTAX, len); /* "2+" */

    while (c.no > 0) {
        const uint8_t top = c.ops[c.no - 1].op;
        const uint8_t pos = c.ops[c.no - 1].pos;
        if (top == OP_LPAREN) return make_err(EXPR_ERR_UNBALANCED, pos);
        st = apply_top(&c);
        if (st != EXPR_OK) return make_err(st, pos);
    }
    if (c.nv != 1) return make_err(EXPR_ERR_SYNTAX, len); /* defensive */

    res.status = EXPR_OK;
    res.value = c.vals[0];
    res.pos = 0;
    return res;
}

const char *expr_strerror(expr_status_t status)
{
    switch (status) {
    case EXPR_OK: return "ok";
    case EXPR_ERR_EMPTY: return "empty expression";
    case EXPR_ERR_SYNTAX: return "syntax error";
    case EXPR_ERR_BAD_CHAR: return "invalid character";
    case EXPR_ERR_BAD_NUMBER: return "malformed number";
    case EXPR_ERR_UNKNOWN_NAME: return "unknown function or constant";
    case EXPR_ERR_EXPECT_PAREN: return "expected '(' after function name";
    case EXPR_ERR_UNBALANCED: return "unbalanced parentheses";
    case EXPR_ERR_DIV_ZERO: return "division by zero";
    case EXPR_ERR_DOMAIN: return "math domain error";
    case EXPR_ERR_OVERFLOW: return "result out of range";
    case EXPR_ERR_TOO_LONG: return "expression too long";
    case EXPR_ERR_TOO_COMPLEX: return "expression nested too deeply";
    default: return "unknown error";
    }
}
