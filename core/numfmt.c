/*
 * numfmt.c - exact binary32 -> decimal conversion.
 *
 * First version scaled the value by 10^k in float arithmetic and then rounded.
 * The scaling itself rounds (at ~6.3e6 a float only has 0.5 resolution), so
 * the final rounding decision was made on an already-rounded number and 1/3
 * printed as 0.3333334. The unit tests caught it.
 *
 * This version is exact: every binary32 value is mant * 2^e, so multiplying
 * by 2^149 turns it into an integer of at most 277 bits. We hold that in a
 * small fixed-size big integer with 16-bit limbs (so only 32-bit arithmetic
 * is needed, which the AVR has in libgcc), split it into integer and fraction
 * parts, and generate decimal digits exactly. Rounding is half-up on the 8th
 * significant digit.
 */
#include "numfmt.h"

#include <stdint.h>
#include <string.h>

#define FRAC_BITS 149          /* 2^-149 is the smallest binary32 subnormal */
#define BIG_LIMBS 18           /* 18 x 16 = 288 bits >= 24 + 253 */
#define FRAC_LIMBS 10          /* limbs 0..9 hold the fraction (bits 0..148) */
#define FRAC_TOP_BITS (FRAC_BITS - 16 * (FRAC_LIMBS - 1)) /* 5 */
#define INT_DIGITS_MAX 40      /* 2^128 has 39 decimal digits */

typedef uint16_t limb_t;

static int big_is_zero(const limb_t *b, int n)
{
    int i;
    for (i = 0; i < n; i++)
        if (b[i]) return 0;
    return 1;
}

/* b /= 10, returns remainder. */
static uint8_t big_divmod10(limb_t *b, int n)
{
    uint32_t rem = 0;
    int i;
    for (i = n - 1; i >= 0; i--) {
        const uint32_t cur = (rem << 16) | b[i];
        b[i] = (limb_t)(cur / 10u);
        rem = cur % 10u;
    }
    return (uint8_t)rem;
}

/* frac *= 10, returns the integer digit that crossed bit FRAC_BITS. */
static uint8_t frac_mul10(limb_t *f)
{
    uint32_t carry = 0;
    uint8_t digit;
    int i;
    for (i = 0; i < FRAC_LIMBS; i++) {
        const uint32_t cur = (uint32_t)f[i] * 10u + carry;
        f[i] = (limb_t)cur;
        carry = cur >> 16;
    }
    digit = (uint8_t)(f[FRAC_LIMBS - 1] >> FRAC_TOP_BITS);
    f[FRAC_LIMBS - 1] &= (limb_t)((1u << FRAC_TOP_BITS) - 1u);
    return digit;
}

/* Exact 8 leading significant digits of a positive finite value, plus the
 * decimal exponent of the first one (value = d1.d2d3... * 10^exp10). */
static void leading_digits(num_t v, uint8_t sig[8], int *exp10)
{
    limb_t big[BIG_LIMBS];
    limb_t ip[BIG_LIMBS];
    uint8_t int_digits[INT_DIGITS_MAX];
    uint32_t bits, mant, ex, part;
    int shift, li, bit, n_int = 0, n_sig = 0, i;

    memcpy(&bits, &v, sizeof bits);
    ex = (bits >> 23) & 0xFFu;
    mant = bits & 0x7FFFFFu;
    if (ex == 0) {
        shift = 0; /* subnormal: value = mant * 2^-149 */
    } else {
        mant |= 0x800000u;
        shift = (int)ex - 1; /* value * 2^149 = mant * 2^(ex-1) */
    }

    memset(big, 0, sizeof big);
    li = shift / 16;
    bit = shift % 16;
    part = (mant & 0xFFFFu) << bit;
    big[li] = (limb_t)part;
    part = ((mant >> 16) << bit) + (part >> 16);
    big[li + 1] = (limb_t)part;
    if (li + 2 < BIG_LIMBS) big[li + 2] = (limb_t)(part >> 16);

    /* integer part = big >> 149 */
    for (i = 0; i < BIG_LIMBS; i++) {
        const int s = i + FRAC_LIMBS - 1;
        const uint32_t lo = (s < BIG_LIMBS) ? big[s] : 0u;
        const uint32_t hi = (s + 1 < BIG_LIMBS) ? big[s + 1] : 0u;
        ip[i] = (limb_t)((lo >> FRAC_TOP_BITS) | (hi << (16 - FRAC_TOP_BITS)));
    }
    while (!big_is_zero(ip, BIG_LIMBS) && n_int < INT_DIGITS_MAX)
        int_digits[n_int++] = big_divmod10(ip, BIG_LIMBS);

    /* fraction part = low 149 bits */
    for (i = FRAC_LIMBS; i < BIG_LIMBS; i++) big[i] = 0;
    big[FRAC_LIMBS - 1] &= (limb_t)((1u << FRAC_TOP_BITS) - 1u);

    if (n_int > 0) {
        *exp10 = n_int - 1;
        for (i = n_int - 1; i >= 0 && n_sig < 8; i--) sig[n_sig++] = int_digits[i];
    } else {
        uint8_t d;
        *exp10 = -1;
        while ((d = frac_mul10(big)) == 0) (*exp10)--;
        sig[n_sig++] = d;
    }
    while (n_sig < 8) sig[n_sig++] = frac_mul10(big);
}

static size_t put(char *out, size_t cap, size_t n, char c)
{
    if (n + 1 < cap) out[n] = c;
    return n + 1;
}

size_t num_format(num_t v, char *out, size_t cap)
{
    uint8_t sig[8];
    char dig[NUMFMT_SIG_DIGITS];
    size_t n = 0;
    int d, k, last;

    if (out == NULL || cap < NUMFMT_MAX_LEN) return 0;

    if (!NUM_ISFINITE(v)) {
        const char *s = (v != v) ? "nan" : (v > 0 ? "inf" : "-inf");
        while (*s) n = put(out, cap, n, *s++);
        out[n] = '\0';
        return n;
    }
    if (v == 0) { /* also folds -0.0 into "0.0" */
        memcpy(out, "0.0", 4);
        return 3;
    }
    if (v < 0) {
        n = put(out, cap, n, '-');
        v = -v;
    }

    leading_digits(v, sig, &d);
    /* round half-up to 7 significant digits */
    if (sig[7] >= 5) {
        for (k = 6; k >= 0; k--) {
            if (++sig[k] < 10) break;
            sig[k] = 0;
        }
        if (k < 0) { /* 9999999.5 -> 10000000 */
            sig[0] = 1;
            d++;
        }
    }
    for (k = 0; k < NUMFMT_SIG_DIGITS; k++) dig[k] = (char)('0' + sig[k]);

    last = NUMFMT_SIG_DIGITS - 1; /* last non-zero digit */
    while (last > 0 && dig[last] == '0') last--;

    if (d >= -4 && d < NUMFMT_SIG_DIGITS) {
        if (d >= 0) {
            for (k = 0; k <= d; k++) n = put(out, cap, n, dig[k]);
            n = put(out, cap, n, '.');
            if (last <= d) {
                n = put(out, cap, n, '0');
            } else {
                for (k = d + 1; k <= last; k++) n = put(out, cap, n, dig[k]);
            }
        } else {
            n = put(out, cap, n, '0');
            n = put(out, cap, n, '.');
            for (k = 0; k < -d - 1; k++) n = put(out, cap, n, '0');
            for (k = 0; k <= last; k++) n = put(out, cap, n, dig[k]);
        }
    } else {
        int e = d;
        n = put(out, cap, n, dig[0]);
        n = put(out, cap, n, '.');
        if (last == 0) {
            n = put(out, cap, n, '0');
        } else {
            for (k = 1; k <= last; k++) n = put(out, cap, n, dig[k]);
        }
        n = put(out, cap, n, 'e');
        n = put(out, cap, n, e < 0 ? '-' : '+');
        if (e < 0) e = -e;
        n = put(out, cap, n, (char)('0' + e / 10));
        n = put(out, cap, n, (char)('0' + e % 10));
    }
    if (n >= cap) return 0;
    out[n] = '\0';
    return n;
}
