/*
 * ref_eval.c - recursive-descent evaluator. NOT used on the board.
 *
 * This was the first, simplest implementation of the grammar. The firmware
 * uses the shunting-yard version in core/expr.c because it has no recursion
 * and a fixed memory bound; this one is kept as an independently written
 * oracle for differential fuzzing (test/fuzz_diff.c). It deliberately shares
 * no code with core/expr.c beyond the status enum.
 */
#include "ref_eval.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

typedef struct {
    const char *s;
    size_t n;
    size_t i;
    expr_status_t err;
    size_t err_pos;
} parser_t;

static num_t sum(parser_t *p);
static num_t unary(parser_t *p);

static bool failed(const parser_t *p) { return p->err != EXPR_OK; }

static num_t fail(parser_t *p, expr_status_t st, size_t pos)
{
    if (!failed(p)) {
        p->err = st;
        p->err_pos = pos;
    }
    return 0;
}

static void skip_ws(parser_t *p)
{
    while (p->i < p->n && (p->s[p->i] == ' ' || p->s[p->i] == '\t')) p->i++;
}

static int peek(parser_t *p)
{
    skip_ws(p);
    return p->i < p->n ? (unsigned char)p->s[p->i] : -1;
}

static num_t checked(parser_t *p, num_t v, size_t pos)
{
    if (!isfinite(v)) return fail(p, EXPR_ERR_OVERFLOW, pos);
    return v;
}

static num_t number(parser_t *p)
{
    const size_t start = p->i;
    size_t j = p->i;
    int digits = 0;
    char buf[64];
    num_t v;

    while (j < p->n && p->s[j] >= '0' && p->s[j] <= '9') { j++; digits++; }
    if (j < p->n && p->s[j] == '.') {
        j++;
        while (j < p->n && p->s[j] >= '0' && p->s[j] <= '9') { j++; digits++; }
    }
    if (!digits) return fail(p, EXPR_ERR_BAD_NUMBER, start);
    if (j < p->n && (p->s[j] == 'e' || p->s[j] == 'E')) {
        size_t k = j + 1;
        if (k < p->n && (p->s[k] == '+' || p->s[k] == '-')) k++;
        if (k >= p->n || p->s[k] < '0' || p->s[k] > '9') return fail(p, EXPR_ERR_BAD_NUMBER, j);
        while (k < p->n && p->s[k] >= '0' && p->s[k] <= '9') k++;
        j = k;
    }
    if (j - start >= sizeof buf) return fail(p, EXPR_ERR_BAD_NUMBER, start);
    memcpy(buf, p->s + start, j - start);
    buf[j - start] = '\0';
    v = strtof(buf, NULL);
    p->i = j;
    return checked(p, v, start);
}

static num_t call(parser_t *p, const char *name, size_t name_pos)
{
    num_t a;
    skip_ws(p);
    if (p->i >= p->n || p->s[p->i] != '(') return fail(p, EXPR_ERR_EXPECT_PAREN, p->i);
    p->i++;
    a = sum(p);
    if (failed(p)) return 0;
    if (peek(p) != ')') return fail(p, EXPR_ERR_UNBALANCED, p->i);
    p->i++;

    if (!strcasecmp(name, "sqrt")) {
        if (a < 0) return fail(p, EXPR_ERR_DOMAIN, name_pos);
        return checked(p, sqrtf(a), name_pos);
    }
    if (!strcasecmp(name, "abs")) return fabsf(a);
    if (!strcasecmp(name, "sin")) return checked(p, sinf(a), name_pos);
    if (!strcasecmp(name, "cos")) return checked(p, cosf(a), name_pos);
    if (!strcasecmp(name, "tan")) return checked(p, tanf(a), name_pos);
    if (!strcasecmp(name, "exp")) return checked(p, expf(a), name_pos);
    if (!strcasecmp(name, "ln")) {
        if (a <= 0) return fail(p, EXPR_ERR_DOMAIN, name_pos);
        return checked(p, logf(a), name_pos);
    }
    /* log */
    if (a <= 0) return fail(p, EXPR_ERR_DOMAIN, name_pos);
    return checked(p, log10f(a), name_pos);
}

static num_t primary(parser_t *p)
{
    const int c = peek(p);
    if (c == '(') {
        num_t v;
        const size_t open = p->i++;
        v = sum(p);
        if (failed(p)) return 0;
        if (peek(p) != ')') return fail(p, EXPR_ERR_UNBALANCED, open);
        p->i++;
        return v;
    }
    if ((c >= '0' && c <= '9') || c == '.') return number(p);
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) {
        const size_t start = p->i;
        char name[16];
        size_t len;
        while (p->i < p->n &&
               ((p->s[p->i] >= 'a' && p->s[p->i] <= 'z') || (p->s[p->i] >= 'A' && p->s[p->i] <= 'Z') ||
                (p->s[p->i] >= '0' && p->s[p->i] <= '9') || p->s[p->i] == '_'))
            p->i++;
        len = p->i - start;
        if (len >= sizeof name) return fail(p, EXPR_ERR_UNKNOWN_NAME, start);
        memcpy(name, p->s + start, len);
        name[len] = '\0';
        if (!strcasecmp(name, "pi")) return 3.14159265358979323846f;
        if (!strcasecmp(name, "e")) return 2.71828182845904523536f;
        if (!strcasecmp(name, "sqrt") || !strcasecmp(name, "abs") || !strcasecmp(name, "sin") ||
            !strcasecmp(name, "cos") || !strcasecmp(name, "tan") || !strcasecmp(name, "ln") ||
            !strcasecmp(name, "log") || !strcasecmp(name, "exp"))
            return call(p, name, start);
        return fail(p, EXPR_ERR_UNKNOWN_NAME, start);
    }
    if (c < 0) return fail(p, EXPR_ERR_SYNTAX, p->n);
    return fail(p, EXPR_ERR_SYNTAX, p->i);
}

static num_t power(parser_t *p)
{
    num_t base = primary(p), ex;
    size_t op_pos;
    if (failed(p)) return 0;
    if (peek(p) != '^') return base;
    op_pos = p->i++;
    ex = unary(p); /* right-assoc, and allows 2^-3 */
    if (failed(p)) return 0;
    if (base == 0 && ex < 0) return fail(p, EXPR_ERR_DIV_ZERO, op_pos);
    if (base < 0 && floorf(ex) != ex) return fail(p, EXPR_ERR_DOMAIN, op_pos);
    if (floorf(ex) == ex && fabsf(ex) <= 1e6f) {
        /* integer exponent: binary exponentiation, written independently */
        unsigned long n = (unsigned long)fabsf(ex);
        num_t acc = 1.0f, sq = base;
        for (;;) {
            if (n % 2u == 1u) acc = acc * sq;
            n /= 2u;
            if (n == 0) break;
            sq = sq * sq;
        }
        return checked(p, ex < 0 ? 1.0f / acc : acc, op_pos);
    }
    return checked(p, powf(base, ex), op_pos);
}

static num_t unary(parser_t *p)
{
    const int c = peek(p);
    if (c == '-') { p->i++; { num_t v = unary(p); return failed(p) ? 0 : -v; } }
    if (c == '+') { p->i++; return unary(p); }
    return power(p);
}

static num_t product(parser_t *p)
{
    num_t v = unary(p);
    for (;;) {
        int c;
        size_t op_pos;
        num_t r;
        if (failed(p)) return 0;
        c = peek(p);
        if (c != '*' && c != '/') return v;
        op_pos = p->i++;
        r = unary(p);
        if (failed(p)) return 0;
        if (c == '*') {
            v = checked(p, v * r, op_pos);
        } else {
            if (r == 0) return fail(p, EXPR_ERR_DIV_ZERO, op_pos);
            v = checked(p, v / r, op_pos);
        }
    }
}

static num_t sum(parser_t *p)
{
    num_t v = product(p);
    for (;;) {
        int c;
        size_t op_pos;
        num_t r;
        if (failed(p)) return 0;
        c = peek(p);
        if (c != '+' && c != '-') return v;
        op_pos = p->i++;
        r = product(p);
        if (failed(p)) return 0;
        v = checked(p, c == '+' ? v + r : v - r, op_pos);
    }
}

expr_result_t ref_eval(const char *src, size_t len)
{
    parser_t p;
    expr_result_t res;
    num_t v;

    memset(&res, 0, sizeof res);
    p.s = src;
    p.n = len;
    p.i = 0;
    p.err = EXPR_OK;
    p.err_pos = 0;

    if (len > EXPR_MAX_LEN) { res.status = EXPR_ERR_TOO_LONG; res.pos = EXPR_MAX_LEN; return res; }
    if (peek(&p) < 0) { res.status = EXPR_ERR_EMPTY; return res; }

    v = sum(&p);
    if (!failed(&p) && peek(&p) >= 0) {
        const char c = p.s[p.i];
        fail(&p, c == ')' ? EXPR_ERR_UNBALANCED : EXPR_ERR_SYNTAX, p.i);
    }
    if (failed(&p)) {
        res.status = p.err;
        res.pos = (uint8_t)p.err_pos;
        return res;
    }
    res.status = EXPR_OK;
    res.value = v;
    return res;
}
