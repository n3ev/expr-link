/*
 * fuzz_diff.c - differential fuzzing: core/expr.c (shunting-yard, on the
 * board) vs test/ref_eval.c (recursive descent, independently written).
 *
 * Three input families:
 *   valid    generated from the grammar     -> results must match bit-for-bit,
 *                                              including which runtime error
 *   mutated  valid input with 1-3 byte edits -> OK/error must agree
 *   garbage  random bytes from the alphabet  -> OK/error must agree
 * Plus invariants that must hold for every input: OK implies a finite value,
 * error positions never point past the input. Run under ASan/UBSan.
 */
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "expr.h"
#include "ref_eval.h"

static uint32_t g_rng = 0xBADC0DEu;
static uint32_t rnd(void)
{
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 17;
    g_rng ^= g_rng << 5;
    return g_rng;
}
static uint32_t rn(uint32_t n) { return rnd() % n; }

typedef struct {
    char s[512];
    size_t n;
} sbuf_t;

static void put(sbuf_t *b, const char *s)
{
    while (*s && b->n < sizeof b->s - 1) b->s[b->n++] = *s++;
    b->s[b->n] = '\0';
}

static void ws(sbuf_t *b)
{
    if (rn(6) == 0) put(b, rn(4) ? " " : "\t");
}

static void gen_number(sbuf_t *b)
{
    char t[32];
    switch (rn(6)) {
    case 0: snprintf(t, sizeof t, "%u", rn(10)); break;
    case 1: snprintf(t, sizeof t, "%u", rn(100000)); break;
    case 2: snprintf(t, sizeof t, "%u.%u", rn(1000), rn(1000)); break;
    case 3: snprintf(t, sizeof t, ".%u", rn(100)); break;
    case 4: snprintf(t, sizeof t, "%u.", rn(100)); break;
    default:
        snprintf(t, sizeof t, "%u.%u%c%s%u", rn(10), rn(100), rn(2) ? 'e' : 'E',
                 rn(3) == 0 ? "-" : (rn(2) ? "+" : ""), rn(40));
        break;
    }
    put(b, t);
}

static void gen_expr(sbuf_t *b, int depth);

static void gen_atom(sbuf_t *b, int depth)
{
    static const char *const fns[] = {"sqrt", "abs", "sin", "cos", "tan", "ln", "log", "exp", "SQRT", "Abs"};
    const uint32_t k = depth > 0 ? rn(10) : rn(4);
    if (k < 3) {
        gen_number(b);
    } else if (k == 3) {
        put(b, rn(2) ? "pi" : (rn(2) ? "e" : "PI"));
    } else if (k < 6) {
        put(b, fns[rn(sizeof fns / sizeof fns[0])]);
        ws(b);
        put(b, "(");
        gen_expr(b, depth - 1);
        put(b, ")");
    } else if (k < 8) {
        put(b, "(");
        gen_expr(b, depth - 1);
        put(b, ")");
    } else {
        put(b, rn(4) ? "-" : "+");
        ws(b);
        gen_atom(b, depth - 1);
    }
}

static void gen_expr(sbuf_t *b, int depth)
{
    static const char ops[] = "+-*/^";
    int terms = 1 + (int)rn(depth > 0 ? 4 : 2);
    while (terms--) {
        ws(b);
        gen_atom(b, depth);
        ws(b);
        if (terms) {
            const char op[2] = {ops[rn(5)], 0};
            put(b, op);
            if (op[0] == '^' || op[0] == '*' || op[0] == '/') {
                if (rn(5) == 0) put(b, "-"); /* 2^-3, 4*-2 */
            }
        }
    }
}

static void gen_garbage(sbuf_t *b)
{
    static const char alpha[] = "0123456789.+-*/^() eEpisqrtabcoxnlg\t";
    const size_t n = rn(40);
    size_t i;
    b->n = 0;
    for (i = 0; i < n; i++) {
        char c = alpha[rn(sizeof alpha - 1)];
        if (rn(50) == 0) c = (char)rnd(); /* anything, including NUL */
        b->s[b->n++] = c;
    }
    b->s[b->n] = '\0';
}

static void mutate(sbuf_t *b)
{
    static const char alpha[] = "0123456789.+-*/^() e";
    int edits = 1 + (int)rn(3);
    while (edits--) {
        const size_t at = b->n ? rn((uint32_t)b->n) : 0;
        switch (rn(3)) {
        case 0: /* replace */
            if (b->n) b->s[at] = alpha[rn(sizeof alpha - 1)];
            break;
        case 1: /* delete */
            if (b->n) { memmove(b->s + at, b->s + at + 1, b->n - at); b->n--; }
            break;
        default: /* insert */
            if (b->n < sizeof b->s - 2) {
                memmove(b->s + at + 1, b->s + at, b->n - at + 1);
                b->s[at] = alpha[rn(sizeof alpha - 1)];
                b->n++;
            }
            break;
        }
    }
}

static int runtime_err(expr_status_t s)
{
    return s == EXPR_ERR_DIV_ZERO || s == EXPR_ERR_DOMAIN || s == EXPR_ERR_OVERFLOW;
}

typedef struct {
    unsigned long n, ok, err, skipped_deep;
} stats_t;

static void compare(const sbuf_t *b, int strict, stats_t *st)
{
    const expr_result_t a = expr_eval(b->s, b->n);
    const expr_result_t r = ref_eval(b->s, b->n);
    st->n++;

    /* invariants of the production evaluator */
    if (a.status == EXPR_OK) CHECK(isfinite(a.value), "OK but non-finite: \"%s\"", b->s);
    else CHECK(a.pos <= b->n, "error pos %u past end (%zu): \"%s\"", a.pos, b->n, b->s);

    if (a.status == EXPR_ERR_TOO_COMPLEX || a.status == EXPR_ERR_TOO_LONG) {
        st->skipped_deep++; /* reference has no depth limit */
        return;
    }
    if (a.status == EXPR_OK || r.status == EXPR_OK) {
        CHECK(a.status == r.status, "OK/error disagree on \"%s\": sy=%d(%s) ref=%d(%s)", b->s,
              a.status, expr_strerror(a.status), r.status, expr_strerror(r.status));
        if (a.status == EXPR_OK && r.status == EXPR_OK)
            CHECK(memcmp(&a.value, &r.value, sizeof a.value) == 0,
                  "value mismatch on \"%s\": sy=%.9g ref=%.9g", b->s, (double)a.value,
                  (double)r.value);
        st->ok += a.status == EXPR_OK;
        st->err += a.status != EXPR_OK;
        return;
    }
    st->err++;
    if (strict && (runtime_err(a.status) || runtime_err(r.status)))
        CHECK(a.status == r.status, "runtime error differs on \"%s\": sy=%s ref=%s", b->s,
              expr_strerror(a.status), expr_strerror(r.status));
}

int main(int argc, char **argv)
{
    const unsigned long iters = argc > 1 ? strtoul(argv[1], NULL, 10) : 100000;
    stats_t valid = {0, 0, 0, 0}, mutated = {0, 0, 0, 0}, garbage = {0, 0, 0, 0};
    unsigned long i;
    sbuf_t b;

    for (i = 0; i < iters && g_failures < 20; i++) {
        b.n = 0;
        b.s[0] = '\0';
        gen_expr(&b, (int)rn(5));
        if (b.n > EXPR_MAX_LEN) continue;
        compare(&b, 1, &valid);

        mutate(&b);
        compare(&b, 0, &mutated);

        gen_garbage(&b);
        compare(&b, 0, &garbage);
    }
    printf("  valid:   %lu inputs, %lu ok, %lu runtime errors, %lu too deep\n", valid.n, valid.ok,
           valid.err, valid.skipped_deep);
    printf("  mutated: %lu inputs, %lu ok, %lu errors\n", mutated.n, mutated.ok, mutated.err);
    printf("  garbage: %lu inputs, %lu ok, %lu errors\n", garbage.n, garbage.ok, garbage.err);
    CHECK(valid.ok > valid.n / 4, "generator should mostly produce evaluable input");
    CHECK_DONE("fuzz_diff");
}
