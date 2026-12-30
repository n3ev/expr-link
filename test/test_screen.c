/*
 * test_screen.c - reads the text back out of the screen pictures.
 *
 *   test_screen           run the checks
 *   test_screen --show    print the pictures instead
 */
#include <stdbool.h>
#include <string.h>

#include "check.h"
#include "font5x7.h"
#include "screen.h"

static bool pixel(int x, int y) { return g_screen[y / 8][x] >> (y % 8) & 1; }

/* The character drawn at x,y in this size. 0 if it isn't one from the font. */
static char read_char(int x, int y, int sx, int sy)
{
    for (int ch = 0; ch < 95; ch++) {
        bool same = true;
        for (int px = 0; px < 5 * sx && same; px++)
            for (int py = 0; py < 7 * sy && same; py++)
                same = pixel(x + px, y + py) == (font5x7[ch][px / sx] >> (py / sy) & 1);
        if (same) return (char)(' ' + ch);
    }
    return 0;
}

/* Text starting at x,y, without the spaces after it. */
static const char *read_text(int x, int y, int sx, int sy)
{
    static char out[32];
    int n = 0;
    for (; x + 5 * sx <= SCREEN_W; x += 6 * sx) out[n++] = read_char(x, y, sx, sy);
    while (n && out[n - 1] == ' ') n--;
    out[n] = '\0';
    return out;
}

static void expect(const char *want, int x, int y, int sx, int sy)
{
    const char *got = read_text(x, y, sx, sy);
    CHECK(strcmp(got, want) == 0, "at %d,%d size %dx%d: got \"%s\", want \"%s\"", x, y, sx, sy, got, want);
}

static void show(const char *title)
{
    static bool on;
    if (!title) {
        on = true;
        return;
    }
    if (!on) return;
    printf("%s\n", title);
    for (int y = 0; y < SCREEN_H_PX; y++) {
        for (int x = 0; x < SCREEN_W; x++) putchar(pixel(x, y) ? '#' : '.');
        putchar('\n');
    }
}

static responder_event_t answer(packet_t *req, const char *expr)
{
    const size_t n = strlen(expr);
    const expr_result_t r = expr_eval(expr, n);
    responder_event_t ev = {.fresh = true, .req = req};
    memset(req, 0, sizeof *req);
    req->len = (uint8_t)n;
    memcpy(req->payload, expr, n);
    ev.rsp.status = (uint8_t)r.status;
    ev.rsp.value = r.value;
    ev.rsp.pos = r.pos;
    ev.rsp.eval_us = 348;
    return ev;
}

int main(int argc, char **argv)
{
    packet_t req;
    responder_event_t rsp;
    link_event_t ev = {.type = LINK_EV_RESULT, .attempts = 1, .rtt_ms = 12};
    char text[128];

    if (argc > 1 && strcmp(argv[1], "--show") == 0) show(NULL);

    screen_boot("board A", "looking for board B");
    show("boot");
    expect("expr-link", 0, 0, 1, 1);
    expect("board A", 2, 21, 3, 3);
    expect("looking for board B", 0, 56, 1, 1);

    /* board A: typing, sent, answered */
    screen_typing("-sqrt(2", 7);
    show("typing");
    expect("-sqrt(2_", 0, 21, 2, 3);
    expect("", 0, 56, 1, 1);
    screen_sent("-sqrt(2+4.25*8)", 15);
    show("sent");
    expect("A: expression", 0, 0, 1, 1);
    expect("-sqrt(2+4.", 0, 9, 2, 3);
    expect("25*8)", 0, 33, 2, 3);
    expect("sent to board B", 0, 56, 1, 1);
    screen_reply(&ev);
    show("answered");
    expect("25*8)", 0, 33, 2, 3);
    expect("answered in 12 ms", 0, 56, 1, 1);
    ev.attempts = 3;
    ev.rtt_ms = 512;
    screen_reply(&ev);
    expect("sent 3x, took 512 ms", 0, 56, 1, 1);
    ev.type = LINK_EV_FAILED;
    screen_reply(&ev);
    expect("no reply from B", 0, 56, 1, 1);

    /* board B: answer, long answer, error, a repeat */
    rsp = answer(&req, "-sqrt(2+4.25*8)");
    screen_answer(&rsp);
    show("result");
    expect("-sqrt(2+4.25*8)", 0, 0, 1, 1);
    expect("-6.0", 18, 18, 4, 4);
    expect("348 us", 0, 56, 1, 1);
    sensor_t cur = {.found = true, .ma_x10 = 123, .millivolts = 3288};
    screen_current(&cur);
    show("result with current");
    expect("348 us   OLED 12.3 mA", 0, 56, 1, 1);
    cur.ma_x10 = -4;
    screen_current(&cur);
    expect("348 us   OLED -0.4 mA", 0, 56, 1, 1);
    rsp.rsp.eval_us = 65535;
    cur.ma_x10 = 3999;
    screen_answer(&rsp);
    screen_current(&cur);
    expect("65535 us     399.9 mA", 0, 56, 1, 1);
    cur.found = false;
    screen_current(&cur);
    rsp = answer(&req, "1/3");
    screen_answer(&rsp);
    show("long result");
    expect("0.3333333", 11, 21, 2, 3);
    rsp = answer(&req, "-1/3e20");
    screen_answer(&rsp);
    show("longest kind of result");
    rsp.fresh = false;
    screen_answer(&rsp);
    expect("sent again", 0, 56, 1, 1);
    rsp = answer(&req, "1/0");
    screen_answer(&rsp);
    show("error");
    expect("error at 2", 0, 56, 1, 1);

    /* every error message fits in whole words */
    for (int s = EXPR_ERR_EMPTY; s <= EXPR_ERR_TOO_COMPLEX; s++) {
        rsp.rsp.status = (uint8_t)s;
        screen_answer(&rsp);
        show(expr_strerror((expr_status_t)s));
    }

    /* every length, with and without spaces. The sanitizers catch any write outside the picture. */
    for (size_t n = 0; n <= EXPR_MAX_LEN; n++) {
        for (size_t i = 0; i < n; i++) text[i] = (char)('0' + i % 10);
        screen_sent(text, (uint8_t)n);
        if (n > 63) { /* six small lines of 21 */
            const int y = 8 + (6 - (int)(n + 20) / 21) * 4;
            CHECK(read_char(0, y, 1, 1) == '0', "%zu characters: first one missing", n);
            CHECK(read_char((int)((n - 1) % 21) * 6, y + (int)((n - 1) / 21) * 8, 1, 1) == text[n - 1],
                  "%zu characters: last one missing", n);
        }
        screen_typing(text, (uint8_t)n);
        for (size_t i = 7; i < n; i += 9) text[i] = ' ';
        screen_sent(text, (uint8_t)n);
        screen_boot(text, "x");
    }
    memset(text, '9', sizeof text);
    screen_typing(text, 127);
    show("120 characters");
    CHECK(read_char(15 * 6, 48, 1, 1) == '_', "cursor missing after 120 characters");

    CHECK_DONE("test_screen");
}
