/*
 * exprcli - run the board's evaluator and formatter on the host.
 *
 *   exprcli            one expression per stdin line ->
 *                        "OK <float bits hex> <formatted>"  or
 *                        "ERR <status> <pos> <message>"
 *   exprcli --fmt      one float bit pattern (hex) per line -> formatted text
 *   exprcli --wire     one expression per line -> the bytes A sends for it and
 *                      the bytes B answers with, in hex
 *
 * Used by test/oracle.py (comparison against Python) and sim/e2e.py
 * (expected output for the firmware running in the simulator).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "expr.h"
#include "numfmt.h"
#include "proto.h"

static void put_frame(const packet_t *p, char end)
{
    uint8_t wire[PKT_MAX_WIRE];
    const size_t n = proto_build(p, wire, sizeof wire);
    for (size_t i = 0; i < n; i++) printf("%02x", wire[i]);
    putchar(end);
}

static void put_wire(const char *expr, size_t n, uint8_t seq)
{
    packet_t p = {.type = PKT_EVAL_REQ, .seq = seq, .len = (uint8_t)n};
    const expr_result_t r = expr_eval(expr, n);
    const eval_rsp_t rsp = {.status = (uint8_t)r.status, .value = r.value, .pos = r.pos, .eval_us = 348};
    if (n > PKT_MAX_PAYLOAD) return;
    memcpy(p.payload, expr, n);
    put_frame(&p, ' ');
    p.type = PKT_EVAL_RSP;
    proto_put_eval_rsp(&p, &rsp);
    put_frame(&p, '\n');
}

int main(int argc, char **argv)
{
    char line[1024];
    char out[NUMFMT_MAX_LEN];
    const int fmt_mode = argc > 1 && strcmp(argv[1], "--fmt") == 0;
    const int wire_mode = argc > 1 && strcmp(argv[1], "--wire") == 0;
    uint8_t seq = 0;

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
        } else if (wire_mode) {
            put_wire(line, n, seq++);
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
