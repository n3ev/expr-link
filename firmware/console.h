/*
 * console.h - text output and line input on the console.
 * String literals are passed with PSTR() so they stay in flash: on AVR,
 * ordinary const data is copied into the 8 KB of RAM at startup.
 */
#ifndef CONSOLE_H
#define CONSOLE_H

#include <stdbool.h>
#include <stdint.h>

#include "num.h"
#include "platform.h"

#define LINE_MAX 128

typedef struct {
    char buf[LINE_MAX];
    uint8_t len;
    bool overflow; /* more characters were typed than fit */
    bool last_cr;
} line_t;

void con_putc(char c);
void con_puts(const char *s);      /* RAM string */
void con_puts_P(const char *s);    /* flash string (PSTR) */
void con_putn(const char *s, uint8_t n);
void con_u32(uint32_t v);
void con_num(num_t v);
void con_nl(void);
void con_spaces(uint8_t n);

/* Feed one received byte (with echo). Returns true when Enter completes a
 * line; the line is then in l->buf (NUL-terminated), length l->len. */
bool line_feed(line_t *l, int ch);
void line_reset(line_t *l);

#endif
