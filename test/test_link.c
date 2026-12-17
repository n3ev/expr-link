/*
 * test_link.c - commander <-> responder over a simulated noisy UART.
 *
 * Both state machines run unmodified; only link_io_t is faked. Time advances
 * in 1 ms ticks and each direction carries at most BYTES_PER_MS bytes per
 * tick, which is what a 38400 baud 8N1 line delivers.
 */
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "link.h"

#define BYTES_PER_MS 4 /* 38400 baud / 10 bits per byte = 3.84 bytes/ms */
#define QCAP 4096

typedef struct {
    uint8_t q[QCAP];
    size_t head, tail;
} fifo_t;

static void fifo_put(fifo_t *f, uint8_t b)
{
    if ((f->tail + 1) % QCAP != f->head) {
        f->q[f->tail] = b;
        f->tail = (f->tail + 1) % QCAP;
    }
}
static int fifo_get(fifo_t *f)
{
    int b;
    if (f->head == f->tail) return -1;
    b = f->q[f->head];
    f->head = (f->head + 1) % QCAP;
    return b;
}
static size_t fifo_len(const fifo_t *f) { return (f->tail + QCAP - f->head) % QCAP; }

typedef struct {
    double ber;        /* probability each data bit is flipped */
    double drop;       /* probability a byte is lost */
    int dead;          /* 1: nothing gets through */
    uint32_t delay_ms; /* extra latency added to every byte */
} channel_t;

typedef struct {
    fifo_t wire;          /* bytes written, not yet delivered */
    fifo_t rx;            /* bytes delivered to the receiver */
    uint32_t stamp[QCAP]; /* time each wire byte was written */
    channel_t ch;
    unsigned long flipped, dropped, delivered;
} direction_t;

typedef struct {
    uint32_t now;
    direction_t a2b, b2a;
} world_t;

static world_t W;
static uint32_t g_rng = 0xC0FFEEu;

static double urand(void)
{
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 17;
    g_rng ^= g_rng << 5;
    return (double)g_rng / 4294967296.0;
}

static void dir_write(direction_t *d, const uint8_t *p, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        d->stamp[d->wire.tail] = W.now;
        fifo_put(&d->wire, p[i]);
    }
}

static void dir_tick(direction_t *d)
{
    int k;
    for (k = 0; k < BYTES_PER_MS; k++) {
        int b, bit;
        if (d->wire.head == d->wire.tail) return;
        if (W.now - d->stamp[d->wire.head] < d->ch.delay_ms) return;
        b = fifo_get(&d->wire);
        if (d->ch.dead) { d->dropped++; continue; }
        if (urand() < d->ch.drop) { d->dropped++; continue; }
        for (bit = 0; bit < 8; bit++) {
            if (urand() < d->ch.ber) { b ^= 1 << bit; d->flipped++; }
        }
        fifo_put(&d->rx, (uint8_t)b);
        d->delivered++;
    }
}

/* io callbacks: ctx is the (tx, rx) pair for one board */
typedef struct {
    direction_t *tx, *rx;
} port_t;

static void io_write(void *ctx, const uint8_t *p, size_t n) { dir_write(((port_t *)ctx)->tx, p, n); }
static int io_read(void *ctx) { return fifo_get(&((port_t *)ctx)->rx->rx); }
static uint32_t io_millis(void *ctx) { (void)ctx; return W.now; }

static port_t g_port_a = {&W.a2b, &W.b2a};
static port_t g_port_b = {&W.b2a, &W.a2b};
static const link_io_t g_io_a = {io_write, io_read, io_millis, NULL, &g_port_a};
static const link_io_t g_io_b = {io_write, io_read, io_millis, NULL, &g_port_b};

static void world_reset(void)
{
    memset(&W, 0, sizeof W);
}

static void world_tick(responder_t *r)
{
    responder_event_t rev;
    W.now++;
    dir_tick(&W.a2b);
    dir_tick(&W.b2a);
    while (responder_poll(r, &rev)) { }
}

/* Run one request to completion, return the event. */
static link_event_t run_request(commander_t *c, responder_t *r, const char *expr)
{
    link_event_t ev;
    const uint32_t limit = W.now + 10000;
    memset(&ev, 0, sizeof ev);
    CHECK(commander_send_eval(c, expr, strlen(expr)), "send accepted");
    while (W.now < limit) {
        world_tick(r);
        if (commander_poll(c, &ev)) return ev;
    }
    CHECK(0, "request never completed: %s", expr);
    return ev;
}

static const char *const k_pool[] = {
    "-sqrt(2+4.25*8)", "1+2*3", "(1+2)*3", "2^10", "1/3", "sqrt(2)", "1/0", "sqrt(-4)",
    "((((1+1)*2)+1)*2)", "-2^2", "pi*2", "2+", "abs(-3.5)*4", "ln(e)", "3.14159*7.25-1e3",
    "10/4/5", "sin(pi/6)", "(", "exp(1)", "1.5e3*2.5e-2",
    "1+2+3+4+5+6+7+8+9+10+11+12+13+14+15+16+17+18+19+20+21+22+23+24+25+26+27+28+29+30+31+32",
};
#define POOL_N (sizeof k_pool / sizeof k_pool[0])

typedef struct {
    unsigned long ok, failed, wrong, attempts_total, max_attempts;
    unsigned long rtt_total, rtt_max;
} tally_t;

static void soak(const char *name, double ber, double drop, unsigned long n, tally_t *t)
{
    commander_t c;
    responder_t r;
    unsigned long i;

    world_reset();
    W.a2b.ch.ber = W.b2a.ch.ber = ber;
    W.a2b.ch.drop = W.b2a.ch.drop = drop;
    commander_init(&c, &g_io_a, 0);
    responder_init(&r, &g_io_b);
    memset(t, 0, sizeof *t);

    for (i = 0; i < n; i++) {
        const char *expr = k_pool[(size_t)(urand() * (double)POOL_N)];
        const expr_result_t want = expr_eval(expr, strlen(expr));
        const link_event_t ev = run_request(&c, &r, expr);
        if (ev.type == LINK_EV_FAILED) {
            t->failed++;
            continue;
        }
        if (ev.type != LINK_EV_RESULT || ev.rsp.status != want.status ||
            (want.status == EXPR_OK && memcmp(&ev.rsp.value, &want.value, sizeof want.value) != 0)) {
            t->wrong++;
            fprintf(stderr, "WRONG ANSWER for \"%s\": status %d value %g\n", expr, ev.rsp.status,
                    (double)ev.rsp.value);
            continue;
        }
        t->ok++;
        t->attempts_total += ev.attempts;
        if (ev.attempts > t->max_attempts) t->max_attempts = ev.attempts;
        t->rtt_total += ev.rtt_ms;
        if (ev.rtt_ms > t->rtt_max) t->rtt_max = ev.rtt_ms;
    }
    printf("  %-28s BER=%-6g drop=%-6g n=%-5lu ok=%-5lu failed=%-3lu wrong=%lu "
           "mean_tx=%.3f max_tx=%lu rtt_mean=%.1fms rtt_max=%lums | bits flipped=%lu bytes dropped=%lu "
           "| B: evaluated=%lu dup=%lu | A: retx=%lu stale=%lu | crc_err=%lu len_err=%lu\n",
           name, ber, drop, n, t->ok, t->failed, t->wrong,
           t->ok ? (double)t->attempts_total / (double)t->ok : 0.0, t->max_attempts,
           t->ok ? (double)t->rtt_total / (double)t->ok : 0.0, t->rtt_max,
           W.a2b.flipped + W.b2a.flipped, W.a2b.dropped + W.b2a.dropped,
           (unsigned long)r.stats.evaluated, (unsigned long)r.stats.duplicates,
           (unsigned long)c.stats.retransmits, (unsigned long)c.stats.stale,
           (unsigned long)(c.rx.stats.crc_errors + r.rx.stats.crc_errors),
           (unsigned long)(c.rx.stats.length_errors + r.rx.stats.length_errors));
}

static void test_soak(void)
{
    tally_t t;

    soak("clean", 0, 0, 3000, &t);
    CHECK(t.ok == 3000 && t.max_attempts == 1, "clean link: every request first time");

    soak("noisy (1e-4)", 1e-4, 1e-4, 5000, &t);
    CHECK(t.wrong == 0, "noisy: no wrong answers");
    CHECK(t.failed == 0, "noisy: nothing should exhaust 4 attempts, %lu did", t.failed);
    CHECK(t.max_attempts > 1, "noisy: expected some retransmissions");

    soak("harsh (1e-3, 1% drop)", 1e-3, 1e-2, 3000, &t);
    CHECK(t.wrong == 0, "harsh: no wrong answers");
    CHECK(t.ok + t.failed == 3000, "harsh: every request ends in a result or a reported failure");

    soak("brutal (1e-2, 5% drop)", 1e-2, 5e-2, 1000, &t);
    CHECK(t.wrong == 0, "brutal: no wrong answers, failures are reported instead");
    CHECK(t.ok + t.failed == 1000, "brutal: nothing hangs");
}

/* A lost reply must be resent from the cache, not evaluated twice. */
static void test_lost_reply_uses_cache(void)
{
    commander_t c;
    responder_t r;
    link_event_t ev;
    const uint32_t start = 0;

    world_reset();
    commander_init(&c, &g_io_a, 0);
    responder_init(&r, &g_io_b);
    W.b2a.ch.dead = 1; /* first reply is lost */
    CHECK(commander_send_eval(&c, "6*7", 3), "send");
    while (W.now < start + 100) { world_tick(&r); commander_poll(&c, &ev); }
    CHECK(r.stats.evaluated == 1, "evaluated once");
    W.b2a.ch.dead = 0;
    ev.type = 0;
    while (W.now < 2000 && !commander_poll(&c, &ev)) world_tick(&r);
    CHECK(ev.type == LINK_EV_RESULT && ev.rsp.value == 42.0f, "result arrives after retry");
    CHECK(ev.attempts == 2, "two transmissions, got %u", ev.attempts);
    CHECK(r.stats.evaluated == 1 && r.stats.duplicates == 1,
          "duplicate served from cache (evaluated=%lu dup=%lu)", (unsigned long)r.stats.evaluated,
          (unsigned long)r.stats.duplicates);
    CHECK(ev.rtt_ms >= LINK_TIMEOUT_MS, "rtt includes the timeout");
}

/* Evaluator unreachable: commander must give up after LINK_MAX_ATTEMPTS
 * sends, at a predictable time, and recover when the link returns. */
static void test_outage(void)
{
    commander_t c;
    responder_t r;
    link_event_t ev;

    world_reset();
    commander_init(&c, &g_io_a, 0);
    responder_init(&r, &g_io_b);
    W.a2b.ch.dead = 1;
    ev = run_request(&c, &r, "1+1");
    CHECK(ev.type == LINK_EV_FAILED, "outage reported as failure");
    CHECK(ev.attempts == LINK_MAX_ATTEMPTS, "attempts %u", ev.attempts);
    CHECK(ev.rtt_ms == LINK_TIMEOUT_MS * LINK_MAX_ATTEMPTS,
          "gave up after %lu ms (expected %u)", (unsigned long)ev.rtt_ms,
          LINK_TIMEOUT_MS * LINK_MAX_ATTEMPTS);
    CHECK(r.stats.evaluated == 0, "nothing reached B");

    W.a2b.ch.dead = 0;
    ev = run_request(&c, &r, "2+2");
    CHECK(ev.type == LINK_EV_RESULT && ev.rsp.value == 4.0f && ev.attempts == 1,
          "recovers once link returns");
}

/* Commander reboots and restarts at seq 0 with a different expression.
 * A cache keyed on seq alone would replay the old answer. */
static void test_commander_reboot(void)
{
    commander_t c;
    responder_t r;
    link_event_t ev;

    world_reset();
    responder_init(&r, &g_io_b);
    commander_init(&c, &g_io_a, 0);
    ev = run_request(&c, &r, "1+1");
    CHECK(ev.type == LINK_EV_RESULT && ev.rsp.value == 2.0f && ev.seq == 0, "first boot");

    commander_init(&c, &g_io_a, 0); /* reboot: seq back to 0 */
    ev = run_request(&c, &r, "2+2");
    CHECK(ev.type == LINK_EV_RESULT && ev.rsp.value == 4.0f,
          "after reboot got %g, want 4 (stale cache replay?)", (double)ev.rsp.value);
    CHECK(r.stats.evaluated == 2 && r.stats.duplicates == 0, "evaluated fresh");
}

/* Reply slower than the timeout: commander retransmits, then receives two
 * replies for the same seq. The first completes the request; the second must
 * be discarded as stale and must not corrupt the next request. */
static void test_slow_reply(void)
{
    commander_t c;
    responder_t r;
    link_event_t ev;

    world_reset();
    commander_init(&c, &g_io_a, 0);
    responder_init(&r, &g_io_b);
    W.b2a.ch.delay_ms = 300;
    ev = run_request(&c, &r, "3*3");
    CHECK(ev.type == LINK_EV_RESULT && ev.rsp.value == 9.0f && ev.attempts == 2,
          "slow reply accepted on attempt %u", ev.attempts);
    W.b2a.ch.delay_ms = 0;
    ev = run_request(&c, &r, "4*4");
    CHECK(ev.type == LINK_EV_RESULT && ev.rsp.value == 16.0f, "next request unaffected");
    CHECK(c.stats.stale >= 1, "late duplicate counted as stale (%lu)", (unsigned long)c.stats.stale);
}

static void test_ping_and_busy(void)
{
    commander_t c;
    responder_t r;
    link_event_t ev;

    world_reset();
    commander_init(&c, &g_io_a, 200);
    responder_init(&r, &g_io_b);
    CHECK(commander_send_ping(&c), "ping");
    CHECK(!commander_send_eval(&c, "1", 1), "second request refused while busy");
    CHECK(!commander_send_ping(&c), "second ping refused while busy");
    while (W.now < 1000 && !commander_poll(&c, &ev)) world_tick(&r);
    CHECK(ev.type == LINK_EV_PONG && ev.peer_version == PROTO_VERSION &&
              ev.peer_max_len == EXPR_MAX_LEN,
          "pong");
    CHECK(r.stats.pings == 1, "B counted ping");

    /* sequence numbers wrap cleanly through 255 -> 0 */
    {
        int k;
        for (k = 0; k < 120; k++) {
            ev = run_request(&c, &r, "1+1");
            if (ev.type != LINK_EV_RESULT) break;
        }
        CHECK(k == 120 && c.next_seq == (uint8_t)(201 + 120), "seq wrap, next=%u", c.next_seq);
    }

    {
        char big[PKT_MAX_PAYLOAD + 2];
        memset(big, '1', sizeof big);
        CHECK(!commander_send_eval(&c, big, sizeof big), "oversize expression refused locally");
    }
}

int main(int argc, char **argv)
{
    if (argc > 2 && strcmp(argv[1], "--soak") == 0) {
        /* Long run to measure the residual (undetected) error rate. */
        tally_t t;
        const unsigned long n = strtoul(argv[2], NULL, 10);
        soak("long harsh soak", 1e-3, 1e-2, n, &t);
        printf("  wrong answers: %lu in %lu requests\n", t.wrong, n);
        return t.wrong ? 1 : 0;
    }
    test_lost_reply_uses_cache();
    test_outage();
    test_commander_reboot();
    test_slow_reply();
    test_ping_and_busy();
    test_soak();
    (void)fifo_len;
    CHECK_DONE("test_link");
}
