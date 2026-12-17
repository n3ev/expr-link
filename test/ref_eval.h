#ifndef REF_EVAL_H
#define REF_EVAL_H

#include "expr.h"

/* Recursive-descent reference implementation of the same grammar. */
expr_result_t ref_eval(const char *src, size_t len);

#endif
