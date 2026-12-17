/*
 * num.h - numeric type used by the evaluator on every platform.
 *
 * avr-gcc treats `double` as a 32-bit float, so the target can only ever do
 * single-precision maths. The host build uses the same 32-bit type so that the
 * host test suite exercises exactly the arithmetic the board will run, instead
 * of silently testing a more precise 64-bit version.
 */
#ifndef NUM_H
#define NUM_H

#include <math.h>

typedef float num_t;

#define NUM_SQRT(x)  sqrtf(x)
#define NUM_FABS(x)  fabsf(x)
#define NUM_SIN(x)   sinf(x)
#define NUM_COS(x)   cosf(x)
#define NUM_TAN(x)   tanf(x)
#define NUM_LN(x)    logf(x)
#define NUM_LOG10(x) log10f(x)
#define NUM_EXP(x)   expf(x)
#define NUM_POW(x, y) powf((x), (y))
#define NUM_FLOOR(x) floorf(x)
#define NUM_ISFINITE(x) isfinite(x)

#define NUM_PI 3.14159265358979323846f
#define NUM_E  2.71828182845904523536f

#endif
