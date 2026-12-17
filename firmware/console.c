#include "console.h"

#include "numfmt.h"
#include "uart.h"

void con_putc(char c) { uart_putc(UART_CONSOLE, c); }

void con_puts(const char *s)
{
    while (*s) con_putc(*s++);
}

void con_puts_P(const char *s)
{
    char c;
    while ((c = (char)pgm_read_byte(s++)) != '\0') con_putc(c);
}

void con_putn(const char *s, uint8_t n)
{
    while (n--) con_putc(*s++);
}

void con_u32(uint32_t v)
{
    char buf[11];
    uint8_t i = 0;
    do {
        buf[i++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v);
    while (i) con_putc(buf[--i]);
}

void con_num(num_t v)
{
    char buf[NUMFMT_MAX_LEN];
    if (num_format(v, buf, sizeof buf)) con_puts(buf);
}

void con_nl(void) { con_puts_P(PSTR("\r\n")); }

void con_spaces(uint8_t n)
{
    while (n--) con_putc(' ');
}

void line_reset(line_t *l)
{
    l->len = 0;
    l->overflow = false;
    l->buf[0] = '\0';
}

bool line_feed(line_t *l, int ch)
{
    if (ch < 0) return false;
    if (ch == '\n' && l->last_cr) { /* CR LF: the LF is not a second Enter */
        l->last_cr = false;
        return false;
    }
    l->last_cr = (ch == '\r');
    if (ch == '\r' || ch == '\n') {
        l->buf[l->len] = '\0';
        con_nl();
        return true;
    }
    if (ch == 0x08 || ch == 0x7F) { /* backspace / delete */
        if (l->len) {
            l->len--;
            con_puts_P(PSTR("\b \b"));
        }
        return false;
    }
    if (ch >= 0x20 && ch < 0x7F) {
        if (l->len < LINE_MAX - 1) {
            l->buf[l->len++] = (char)ch;
            con_putc((char)ch);
        } else {
            l->overflow = true;
            con_putc('\a');
        }
    }
    return false;
}
