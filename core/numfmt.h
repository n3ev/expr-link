/*
 * numfmt.h - deterministic float -> text conversion.
 *
 * avr-libc's printf has no %f/%g unless a larger printf variant is linked in,
 * and the host's printf would round differently anyway. This formatter is used
 * on both sides so the host tests and the board print identical text.
 *
 * Output: 7 significant digits, trailing zeros trimmed, at least one digit
 * after the point ("-6.0", "0.3333333"). Scientific notation outside
 * [1e-4, 1e7): "1.234568e+10".
 */
#ifndef NUMFMT_H
#define NUMFMT_H

#include <stddef.h>
#include "num.h"

#define NUMFMT_SIG_DIGITS 7
#define NUMFMT_MAX_LEN 16 /* "-1.234567e-38" + NUL fits comfortably */

/* Writes a NUL-terminated string into out (cap >= NUMFMT_MAX_LEN). Returns
 * the string length, or 0 if cap is too small. */
size_t num_format(num_t v, char *out, size_t cap);

#endif
