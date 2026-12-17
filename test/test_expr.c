/*
 * test_expr.c - evaluator and number formatter unit tests.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "expr.h"
#include "numfmt.h"

typedef struct {
    const char *src;
    expr_status_t status;
    float value;      /* expected value when status == EXPR_OK */
    const char *text; /* expected formatted text, or NULL to skip */
    int pos;          /* expected error position, or -1 to skip */
} vec_t;

#define OK(s, v, t) {s, EXPR_OK, v, t, -1}
#define ERR(s, st, p) {s, st, 0, NULL, p}

static const vec_t k_vectors[] = {
    /* the example from the task sheet */
    OK("-sqrt(2+4.25*8)", -6.0f, "-6.0"),

    /* precedence and associativity */
    OK("1+2", 3.0f, "3.0"),
    OK("2+3*4", 14.0f, "14.0"),
    OK("(2+3)*4", 20.0f, "20.0"),
    OK("10/4", 2.5f, "2.5"),
    OK("10-4-3", 3.0f, "3.0"),
    OK("100/10/5", 2.0f, "2.0"),
    OK("2*3/4", 1.5f, "1.5"),
    OK("2^3^2", 512.0f, "512.0"),
    OK("2^10", 1024.0f, "1024.0"),         /* was 1023.999 on the AVR via pow() */
    OK("2^24", 16777216.0f, "1.677722e+07"),
    OK("10^-2", 0.01f, "0.01"),
    OK("1.5^2", 2.25f, "2.25"),
    OK("2^0.5", 1.41421356f, "1.414214"),  /* non-integer: libm powf */
    OK("(2^3)^2", 64.0f, "64.0"),
    OK("-2^2", -4.0f, "-4.0"),
    OK("(-2)^2", 4.0f, "4.0"),
    OK("2^-1", 0.5f, "0.5"),
    OK("2^-3^2", 0.001953125f, "0.001953125"),
    OK("-3*-3", 9.0f, "9.0"),
    OK("2*-3", -6.0f, "-6.0"),
    OK("2--3", 5.0f, "5.0"),
    OK("--3", 3.0f, "3.0"),
    OK("-(-3)", 3.0f, "3.0"),
    OK("+5", 5.0f, "5.0"),
    OK("-+-+1", 1.0f, "1.0"),
    OK("(((((1)))))", 1.0f, "1.0"),
    OK("2*(3+(4-1)*2)", 18.0f, "18.0"),

    /* whitespace */
    OK(" 1 +  2 ", 3.0f, "3.0"),
    OK("\t7\t", 7.0f, "7.0"),
    OK("sqrt ( 9 )", 3.0f, "3.0"),

    /* functions and constants */
    OK("sqrt(16)", 4.0f, "4.0"),
    OK("sqrt(2)", 1.41421356f, "1.414214"),
    OK("SQRT(9)", 3.0f, "3.0"),
    OK("sqrt(sqrt(16))", 2.0f, "2.0"),
    OK("sqrt(0)", 0.0f, "0.0"),
    OK("abs(-7.5)", 7.5f, "7.5"),
    OK("pi", 3.14159265f, "3.141593"),
    OK("e", 2.71828183f, "2.718282"),
    OK("2*pi", 6.28318531f, "6.283185"),
    OK("log(1000)", 3.0f, "3.0"),
    OK("exp(0)", 1.0f, "1.0"),
    OK("sin(0)", 0.0f, "0.0"),
    OK("cos(0)", 1.0f, "1.0"),
    OK("ln(1)", 0.0f, "0.0"),

    /* literals */
    OK("1e3", 1000.0f, "1000.0"),
    OK("2.5e-3", 0.0025f, "0.0025"),
    OK("1E+2", 100.0f, "100.0"),
    OK(".5", 0.5f, "0.5"),
    OK("5.", 5.0f, "5.0"),
    OK("007", 7.0f, "7.0"),
    OK("0.1+0.2", 0.3f, "0.3"),
    OK("1/3", 0.333333333f, "0.3333333"),
    OK("2/3", 0.666666667f, "0.6666667"),
    OK("123456789", 123456792.0f, "1.234568e+08"),
    OK("9999999", 9999999.0f, "9999999.0"),
    OK("1e7", 1e7f, "1.0e+07"),
    OK("0.0001", 0.0001f, "0.0001"),
    OK("0.00001", 0.00001f, "1.0e-05"),
    OK("-0", 0.0f, "0.0"),
    OK("1e-50", 0.0f, "0.0"),        /* underflows to zero: not an error */
    OK("(-2)^3", -8.0f, "-8.0"),     /* negative base, integer exponent */
    OK("0^0", 1.0f, "1.0"),
    OK("3e38", 3e38f, "3.0e+38"),

    /* the longest accepted input: "1+1+...+1" (119 chars) */
    /* (built at runtime below) */

    /* runtime errors: position points at the operator / function */
    ERR("1/0", EXPR_ERR_DIV_ZERO, 1),
    ERR("1/(2-2)", EXPR_ERR_DIV_ZERO, 1),
    ERR("5 + 1/0", EXPR_ERR_DIV_ZERO, 5),
    ERR("sqrt(-1)", EXPR_ERR_DOMAIN, 0),
    ERR("2*sqrt(1-4)", EXPR_ERR_DOMAIN, 2),
    ERR("ln(0)", EXPR_ERR_DOMAIN, 0),
    ERR("log(-1)", EXPR_ERR_DOMAIN, 0),
    ERR("(-8)^(1/3)", EXPR_ERR_DOMAIN, 4),
    ERR("0^-1", EXPR_ERR_DIV_ZERO, 1),
    ERR("3e38*10", EXPR_ERR_OVERFLOW, 4),
    ERR("exp(100)", EXPR_ERR_OVERFLOW, 0),
    ERR("2^200", EXPR_ERR_OVERFLOW, 1),
    ERR("1e39", EXPR_ERR_OVERFLOW, 0),

    /* syntax errors */
    ERR("", EXPR_ERR_EMPTY, 0),
    ERR("   ", EXPR_ERR_EMPTY, 0),
    ERR("2+", EXPR_ERR_SYNTAX, 2),
    ERR("*2", EXPR_ERR_SYNTAX, 0),
    ERR("2**3", EXPR_ERR_SYNTAX, 2),
    ERR("()", EXPR_ERR_SYNTAX, 1),
    ERR("(2", EXPR_ERR_UNBALANCED, 0),
    ERR("2)", EXPR_ERR_UNBALANCED, 1),
    ERR("((1)", EXPR_ERR_UNBALANCED, 0),
    ERR("sqrt 4", EXPR_ERR_EXPECT_PAREN, 5),
    ERR("sqrt", EXPR_ERR_EXPECT_PAREN, 4),
    ERR("sqrt()", EXPR_ERR_SYNTAX, 5),
    ERR("foo(1)", EXPR_ERR_UNKNOWN_NAME, 0),
    ERR("inf", EXPR_ERR_UNKNOWN_NAME, 0),
    ERR("nan", EXPR_ERR_UNKNOWN_NAME, 0),
    ERR("2(3)", EXPR_ERR_SYNTAX, 1),
    ERR("2pi", EXPR_ERR_SYNTAX, 1),
    ERR("2 3", EXPR_ERR_SYNTAX, 2),
    ERR("1.2.3", EXPR_ERR_SYNTAX, 3),
    ERR("0x10", EXPR_ERR_SYNTAX, 1),
    ERR("1e", EXPR_ERR_BAD_NUMBER, 0),
    ERR("1e+", EXPR_ERR_BAD_NUMBER, 0),
    ERR(".", EXPR_ERR_BAD_NUMBER, 0),
    ERR("2 & 3", EXPR_ERR_BAD_CHAR, 2),
    ERR("1;2", EXPR_ERR_BAD_CHAR, 1),
};

static int check_vector(const vec_t *v, size_t len)
{
    char buf[NUMFMT_MAX_LEN];
    const expr_result_t r = expr_eval(v->src, len);
    const int before = g_failures;

    CHECK(r.status == v->status, "\"%s\": status %d (%s), want %d (%s)", v->src, r.status,
          expr_strerror(r.status), v->status, expr_strerror(v->status));
    if (r.status != v->status) return 0;

    if (v->status == EXPR_OK) {
        const float tol = 1e-6f * (fabsf(v->value) > 1 ? fabsf(v->value) : 1);
        CHECK(fabsf(r.value - v->value) <= tol, "\"%s\": value %.9g, want %.9g", v->src,
              (double)r.value, (double)v->value);
        if (v->text) {
            num_format(r.value, buf, sizeof buf);
            CHECK(strcmp(buf, v->text) == 0, "\"%s\": formatted \"%s\", want \"%s\"", v->src,
                  buf, v->text);
        }
    } else if (v->pos >= 0) {
        CHECK(r.pos == v->pos, "\"%s\": error pos %d, want %d", v->src, r.pos, v->pos);
    }
    return g_failures == before;
}

static void test_vectors(void)
{
    size_t k;
    for (k = 0; k < sizeof k_vectors / sizeof k_vectors[0]; k++)
        check_vector(&k_vectors[k], strlen(k_vectors[k].src));
}

static void test_limits(void)
{
    char buf[EXPR_MAX_LEN + 8];
    expr_result_t r;
    size_t k, n;

    /* 119 chars: 60 ones summed */
    n = 0;
    for (k = 0; k < 60; k++) {
        if (k) buf[n++] = '+';
        buf[n++] = '1';
    }
    r = expr_eval(buf, n);
    CHECK(n == 119 && r.status == EXPR_OK && r.value == 60.0f, "long sum: n=%zu st=%d v=%g", n,
          r.status, (double)r.value);

    /* exactly EXPR_MAX_LEN is accepted, one more is rejected */
    memset(buf, ' ', sizeof buf);
    buf[0] = '7';
    r = expr_eval(buf, EXPR_MAX_LEN);
    CHECK(r.status == EXPR_OK && r.value == 7.0f, "max length: st=%d", r.status);
    r = expr_eval(buf, EXPR_MAX_LEN + 1);
    CHECK(r.status == EXPR_ERR_TOO_LONG, "max length + 1: st=%d", r.status);

    /* nesting: depth that fits, depth that does not */
    n = 0;
    for (k = 0; k < EXPR_STACK_DEPTH - 1; k++) buf[n++] = '(';
    buf[n++] = '1';
    for (k = 0; k < EXPR_STACK_DEPTH - 1; k++) buf[n++] = ')';
    r = expr_eval(buf, n);
    CHECK(r.status == EXPR_OK && r.value == 1.0f, "nest %u: st=%d", EXPR_STACK_DEPTH - 1, r.status);

    n = 0;
    for (k = 0; k < EXPR_STACK_DEPTH + 1; k++) buf[n++] = '(';
    buf[n++] = '1';
    for (k = 0; k < EXPR_STACK_DEPTH + 1; k++) buf[n++] = ')';
    r = expr_eval(buf, n);
    CHECK(r.status == EXPR_ERR_TOO_COMPLEX, "nest %u: st=%d", EXPR_STACK_DEPTH + 1, r.status);

    /* a long chain of right-associative powers also grows the stacks */
    n = 0;
    for (k = 0; k < 50; k++) {
        if (k) buf[n++] = '^';
        buf[n++] = '1';
    }
    r = expr_eval(buf, n);
    CHECK(r.status == EXPR_ERR_TOO_COMPLEX, "50x right-assoc ^: st=%d", r.status);

    /* embedded NUL is just an invalid character, not a terminator */
    r = expr_eval("1\0+2", 4);
    CHECK(r.status == EXPR_ERR_BAD_CHAR && r.pos == 1, "embedded NUL: st=%d pos=%d", r.status,
          r.pos);

    /* input is not NUL-terminated: evaluate a prefix only */
    r = expr_eval("2+3*4", 3);
    CHECK(r.status == EXPR_OK && r.value == 5.0f, "prefix: st=%d v=%g", r.status, (double)r.value);

    r = expr_eval(NULL, 0);
    CHECK(r.status == EXPR_ERR_EMPTY, "NULL input");
}

static void test_strerror(void)
{
    int s;
    for (s = 0; s <= EXPR_STATUS_COUNT; s++)
        CHECK(expr_strerror((expr_status_t)s) != NULL && expr_strerror((expr_status_t)s)[0],
              "strerror(%d)", s);
}

static void test_format(void)
{
    static const struct {
        float v;
        const char *s;
    } k[] = {
        {0.0f, "0.0"},          {-0.0f, "0.0"},           {1.0f, "1.0"},
        {-1.0f, "-1.0"},        {10.0f, "10.0"},          {0.5f, "0.5"},
        {0.125f, "0.125"},      {1234567.0f, "1234567.0"}, {12345678.0f, "1.234568e+07"},
        {0.001f, "0.001"},      {0.0001f, "0.0001"},      {0.00009999f, "9.999e-05"},
        {3.4028235e38f, "3.402823e+38"}, {1.17549435e-38f, "1.175494e-38"},
        {9.9999999f, "10.0"},   {99999.996f, "99999.99"},  {0.1f, "0.1"},
        {1e-45f, "1.401298e-45"}, {-123.456f, "-123.456"}, {100.0f, "100.0"},
    };
    char buf[NUMFMT_MAX_LEN];
    char small[4];
    size_t i;
    for (i = 0; i < sizeof k / sizeof k[0]; i++) {
        num_format(k[i].v, buf, sizeof buf);
        CHECK(strcmp(buf, k[i].s) == 0, "format(%.9g) = \"%s\", want \"%s\"", (double)k[i].v, buf,
              k[i].s);
    }
    num_format(INFINITY, buf, sizeof buf);
    CHECK(strcmp(buf, "inf") == 0, "inf -> %s", buf);
    num_format(-INFINITY, buf, sizeof buf);
    CHECK(strcmp(buf, "-inf") == 0, "-inf -> %s", buf);
    num_format(NAN, buf, sizeof buf);
    CHECK(strcmp(buf, "nan") == 0, "nan -> %s", buf);
    CHECK(num_format(1.0f, small, sizeof small) == 0, "too-small buffer must be rejected");
}

/* Every float with a short decimal form must survive format -> parse within
 * the precision we claim (7 significant digits). Sweep a wide range. */
static void test_format_roundtrip(void)
{
    char buf[NUMFMT_MAX_LEN];
    unsigned long i, bad = 0;
    for (i = 0; i < 200000; i++) {
        /* walk the float bit space with a stride, both signs */
        unsigned int bits = (unsigned int)(i * 21473u) & 0x7F7FFFFFu;
        float v, back;
        memcpy(&v, &bits, sizeof v);
        if (!isfinite(v) || v == 0) continue;
        if (i & 1) v = -v;
        num_format(v, buf, sizeof buf);
        back = strtof(buf, NULL);
        if (fabsf(back - v) > 6e-7f * fabsf(v)) {
            if (bad++ < 5) fprintf(stderr, "roundtrip %.9g -> %s -> %.9g\n", (double)v, buf, (double)back);
        }
    }
    CHECK(bad == 0, "%lu values failed format/parse round trip", bad);
}

int main(void)
{
    test_vectors();
    test_limits();
    test_strerror();
    test_format();
    test_format_roundtrip();
    CHECK_DONE("test_expr");
}
