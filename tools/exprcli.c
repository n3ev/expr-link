/*
 * exprcli - run the board's evaluator and formatter on the host.
 *
 *   exprcli            one expression per stdin line ->
 *                        "OK <float bits hex> <formatted>"  or
 *                        "ERR <status> <pos> <message>"
 *   exprcli --fmt      one float bit pattern (hex) per line -> formatted text
 *
 * Used by test/oracle.py (comparison against Python) and sim/e2e.py
 * (expected output for the firmware running in the simulator).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "expr.h"
#include "numfmt.h"

int main(int argc, char **argv)
{
    char line[1024];
    char out[NUMFMT_MAX_LEN];
    const int fmt_mode = argc > 1 && strcmp(argv[1], "--fmt") == 0;

    while (fgets(line, sizeof line, stdin)) {
        size_t n = strlen(line);
        while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = '\0';

        if (fmt_mode) {
            const unsigned long bits = strtoul(line, NULL, 16);
            const unsigned int b32 = (unsigned int)bits;
            float v;
            memcpy(&v, &b32, sizeof v);
            num_format(v, out, sizeof out);
            puts(out);
        } else {
            const expr_result_t r = expr_eval(line, n);
            if (r.status == EXPR_OK) {
                unsigned int bits;
                memcpy(&bits, &r.value, sizeof bits);
                num_format(r.value, out, sizeof out);
                printf("OK %08x %s\n", bits, out);
            } else {
                printf("ERR %d %u %s\n", r.status, r.pos, expr_strerror(r.status));
            }
        }
    }
    return 0;
}
