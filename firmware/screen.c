/*
 * screen.c - what goes on the screens. Plain C with no hardware in it, so
 * test/test_screen.c can check the pictures on the PC.
 *
 * Every picture is a small line on top, one thing as big as it fits in the
 * middle (48 pixels), and a small line at the bottom.
 */
#include "screen.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "font5x7.h"
#include "numfmt.h"

#define CELL_W 6
#define CELL_H 8
#define COLS (SCREEN_W / CELL_W) /* 21 */
#define MID_Y 8
#define MID_H 48
#define MAX_LINES (MID_H / CELL_H)

uint8_t g_screen[SCREEN_PAGES][SCREEN_W];

/* biggest first */
static const struct { uint8_t x, y; } sizes[] = {{4, 4}, {3, 3}, {2, 3}, {2, 2}, {1, 2}, {1, 1}};
#define NSIZES (sizeof sizes / sizeof sizes[0])

typedef struct {
    uint8_t start[MAX_LINES], len[MAX_LINES], count;
} lines_t;

static void draw_char(int x, int y, char ch, int sx, int sy)
{
    if (ch < ' ' || ch > '~') ch = '?';
    const uint8_t *g = font5x7[ch - ' '];
    for (int px = 0; px < 5 * sx; px++) {
        for (int py = 0; py < 7 * sy; py++) {
            const int xx = x + px, yy = y + py;
            if ((g[px / sx] >> (py / sy) & 1) && xx < SCREEN_W && yy < SCREEN_H_PX)
                g_screen[yy / 8][xx] |= (uint8_t)(1u << (yy % 8));
        }
    }
}

static void draw_text(int x, int y, const char *s, size_t n, int sx, int sy)
{
    for (size_t i = 0; i < n; i++) draw_char(x + (int)i * CELL_W * sx, y, s[i], sx, sy);
}

/* A small line. Text that is too long ends in "...". */
static void small_line(int y, const char *s, size_t n)
{
    if (n > COLS) {
        draw_text(0, y, s, COLS - 3, 1, 1);
        draw_text((COLS - 3) * CELL_W, y, "...", 3, 1, 1);
    } else {
        draw_text(0, y, s, n, 1, 1);
    }
}

/* Break s into lines of at most `cols`, at spaces if there are any. With `cut`
 * a long word may be split too. False if it needs more than `rows` lines. */
static bool wrap(const char *s, size_t n, size_t cols, size_t rows, bool cut, lines_t *out)
{
    size_t i = 0;
    out->count = 0;
    while (i < n) {
        size_t take = n - i;
        size_t skip = 0;
        if (take > cols) {
            take = cols;
            while (take && s[i + take] != ' ') take--;
            if (take) {
                skip = 1;
            } else if (cut) {
                take = cols;
            } else {
                return false;
            }
        }
        if (out->count == rows) return false;
        out->start[out->count] = (uint8_t)i;
        out->len[out->count++] = (uint8_t)take;
        i += take + skip;
    }
    return true;
}

static void big_text(const char *s, size_t n, bool centre)
{
    lines_t l;
    size_t k;
    bool fits = false;

    /* as big as possible in whole words, then the same allowing cuts */
    for (int cut = 0; cut < 2 && !fits; cut++) {
        for (k = 0; k < NSIZES; k++) {
            if (!cut && !centre && sizes[k].x < 2) break; /* big and cut beats tiny */
            fits = wrap(s, n, (size_t)(SCREEN_W / (CELL_W * sizes[k].x)),
                        (size_t)(MID_H / (CELL_H * sizes[k].y)), cut, &l);
            if (fits) break;
        }
    }
    if (!fits) { /* only possible with more than 126 characters */
        k = NSIZES - 1;
        n = COLS * MAX_LINES;
        (void)wrap(s, n, COLS, MAX_LINES, true, &l);
    }

    const int sx = sizes[k].x, sy = sizes[k].y;
    int y = MID_Y + (MID_H - (l.count * CELL_H - 1) * sy) / 2; /* the last pixel row is a gap */
    for (int i = 0; i < l.count; i++, y += CELL_H * sy) {
        const int width = l.len[i] * CELL_W * sx - sx;
        draw_text(centre ? (SCREEN_W - width) / 2 : 0, y, s + l.start[i], l.len[i], sx, sy);
    }
}

static void clear(int page, int pages) { memset(g_screen[page], 0, (size_t)pages * SCREEN_W); }

/* The note stays on the left. The sensor's reading goes on the right, shorter or
 * not at all when the note leaves too little room. */
static char s_note[40];
static sensor_t s_sensor;

static void draw_bottom(void)
{
    const int y = SCREEN_H_PX - CELL_H;
    const size_t left = strlen(s_note);
    clear(SCREEN_PAGES - 1, 1);
    small_line(y, s_note, left);
    if (!s_sensor.found) return;

    char buf[24];
    const int t = s_sensor.ma_x10, size = t < 0 ? -t : t;
    const int n = snprintf(buf, sizeof buf, "OLED %s%d.%d mA", t < 0 ? "-" : "", size / 10, size % 10);
    for (int skip = 0; skip <= 5; skip += 5) { /* with "OLED ", then without */
        const int len = n - skip;
        if (left + 1 + (size_t)len <= COLS) {
            draw_text((COLS - len) * CELL_W, y, buf + skip, (size_t)len, 1, 1);
            return;
        }
    }
}

static void bottom_line(const char *s)
{
    snprintf(s_note, sizeof s_note, "%s", s);
    draw_bottom();
}

void screen_current(const sensor_t *s)
{
    s_sensor = *s;
    draw_bottom();
}

void screen_boot(const char *name, const char *note)
{
    clear(0, SCREEN_PAGES);
    small_line(0, "expr-link", 9);
    big_text(name, strlen(name), true);
    bottom_line(note);
}

void screen_typing(const char *s, uint8_t n)
{
    char buf[EXPR_MAX_LEN + 1];
    if (n > EXPR_MAX_LEN) n = EXPR_MAX_LEN;
    memcpy(buf, s, n);
    buf[n] = '_';
    clear(0, SCREEN_PAGES);
    small_line(0, "A: expression", 13);
    big_text(buf, n + 1u, false);
}

void screen_sent(const char *s, uint8_t n)
{
    clear(0, SCREEN_PAGES);
    small_line(0, "A: expression", 13);
    big_text(s, n, false);
    bottom_line("sent to board B");
}

void screen_reply(const link_event_t *ev)
{
    char buf[40];
    const unsigned long ms = ev->rtt_ms;
    if (ev->type == LINK_EV_FAILED)
        snprintf(buf, sizeof buf, "no reply from B");
    else if (ev->type == LINK_EV_PONG)
        snprintf(buf, sizeof buf, "board B is online");
    else if (ev->attempts > 1)
        snprintf(buf, sizeof buf, "sent %ux, took %lu ms", (unsigned)ev->attempts, ms);
    else
        snprintf(buf, sizeof buf, "answered in %lu ms", ms);
    bottom_line(buf);
}

void screen_answer(const responder_event_t *ev)
{
    char buf[40];
    if (!ev->fresh) { /* same answer again, so only the note changes */
        bottom_line("sent again");
        return;
    }
    clear(0, SCREEN_PAGES);
    small_line(0, (const char *)ev->req->payload, ev->req->len);
    if (ev->rsp.status == EXPR_OK) {
        const size_t n = num_format(ev->rsp.value, buf, sizeof buf);
        big_text(buf, n, true);
        snprintf(buf, sizeof buf, "%u us", (unsigned)ev->rsp.eval_us);
    } else {
        const char *e = expr_strerror((expr_status_t)ev->rsp.status);
        big_text(e, strlen(e), true);
        snprintf(buf, sizeof buf, "error at %u", (unsigned)ev->rsp.pos + 1u);
    }
    bottom_line(buf);
}
