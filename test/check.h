/* check.h - tiny assertion helpers for the host test programs. */
#ifndef CHECK_H
#define CHECK_H

#include <stdio.h>

static int g_checks, g_failures;

#define CHECK(cond, ...)                                                   \
    do {                                                                   \
        g_checks++;                                                        \
        if (!(cond)) {                                                     \
            g_failures++;                                                  \
            fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);           \
            fprintf(stderr, __VA_ARGS__);                                  \
            fputc('\n', stderr);                                           \
        }                                                                  \
    } while (0)

#define CHECK_DONE(name)                                                   \
    do {                                                                   \
        printf("%-12s %d checks, %d failures\n", name, g_checks, g_failures); \
        return g_failures ? 1 : 0;                                         \
    } while (0)

#endif
