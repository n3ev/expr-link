/*
 * twin_sim.c - run the two real firmware images on two simulated ATmega2560s.
 *
 * The ELF files are the exact binaries that would be flashed onto hardware.
 * simavr executes them instruction by instruction at 16 MHz with its own
 * models of the USARTs, timers and watchdog. This harness:
 *
 *   - wires A.USART1 TX -> B.USART1 RX and B.USART1 TX -> A.USART1 RX through
 *     a channel model that can flip bits, drop bytes or cut the line;
 *   - connects A's console (USART0) to the terminal, or to a script;
 *   - shows B's console (USART0) as a log;
 *   - keeps the two CPUs in lock-step on simulated time.
 *
 * usage:
 *   twin_sim --a commander.elf --b evaluator.elf [options]
 *     --script FILE   feed lines to A's console, one per prompt (see below);
 *                     piped stdin is treated the same way
 *     --realtime      throttle simulated time to wall-clock time
 *     --ber P         bit error probability on the link (each direction)
 *     --drop P        byte loss probability on the link
 *     --seed N        channel RNG seed (default 1)
 *     --max-sim S     stop after S simulated seconds (default 600)
 *
 * Timing caveat: simavr 1.6 models a USART byte as (UBRR+1) * 16 * 11 CPU
 * cycles - it ignores the U2X double-speed bit and counts a parity slot even
 * when parity is off. The 38400-baud link therefore runs ~2.2x slower in
 * simulation than on hardware (9152 vs 4160 cycles per byte, measured), so
 * round-trip times reported here are conservative.
 *
 * Script lines are typed into A's console whenever A shows its prompt.
 * Lines starting with '!' are harness directives:
 *   !ber P   !drop P   !clean        change the channel
 *   !outage MS                       cut both directions for MS ms
 *   !wait MS                         let simulated time pass
 *   !b TEXT                          type TEXT into B's console
 *   # ...                            comment
 */
#define _DEFAULT_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include "avr_uart.h"
#include "sim_avr.h"
#include "sim_elf.h"
#include "sim_irq.h"

#define MCU "atmega2560"
#define FREQ 16000000UL
#define CONSOLE_BYTE_CYCLES (FREQ / 11520UL) /* 115200 baud, 10 bits/byte */

/* ------------------------------------------------------------ channel model */

typedef struct {
    double ber;
    double drop;
    avr_cycle_count_t outage_until;
    unsigned long bytes, flipped_bits, dropped, cut;
} channel_t;

static uint64_t g_rng_state = 1;
static double urand(void)
{
    /* xorshift64* */
    g_rng_state ^= g_rng_state >> 12;
    g_rng_state ^= g_rng_state << 25;
    g_rng_state ^= g_rng_state >> 27;
    return (double)((g_rng_state * 2685821657736338717ULL) >> 11) / 9007199254740992.0;
}

/* ------------------------------------------------------------ boards */

typedef struct board {
    char tag;
    avr_t *avr;
    avr_irq_t *link_in;
    avr_irq_t *console_in;
    channel_t *tx_channel; /* channel this board's link TX goes into */
    struct board *peer;

    char line[1024]; /* console output not yet terminated by a newline */
    size_t line_len;
    int at_prompt;

    uint8_t inq[8192]; /* bytes waiting to be typed into the console */
    size_t in_head, in_tail;
    avr_cycle_count_t next_in;
    int xoff;  /* simavr's UART input FIFO is full: stop typing */
    int ready; /* has shown its first prompt; typing before that is lost */
} board_t;

static board_t A = {.tag = 'A'}, B = {.tag = 'B'};
static channel_t g_a2b, g_b2a;
static int g_interactive, g_tty_out, g_partial_shown;
static struct termios g_saved_tio;
static int g_tio_saved;

static avr_cycle_count_t now_cycles(void) { return A.avr->cycle > B.avr->cycle ? A.avr->cycle : B.avr->cycle; }
static double now_ms(void) { return (double)now_cycles() * 1000.0 / (double)FREQ; }

static void restore_tty(void)
{
    if (g_tio_saved) tcsetattr(STDIN_FILENO, TCSANOW, &g_saved_tio);
}

static void on_signal(int sig)
{
    restore_tty();
    signal(sig, SIG_DFL);
    raise(sig);
}

static void queue_input(board_t *b, const char *s, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        size_t next = (b->in_tail + 1) % sizeof b->inq;
        if (next == b->in_head) break;
        b->inq[b->in_tail] = (uint8_t)s[i];
        b->in_tail = next;
    }
}

static int input_pending(const board_t *b) { return b->in_head != b->in_tail; }

/* Print a finished console line. In interactive mode, A's partially typed
 * line is on screen; clear it, print the line, then redraw it. */
static void emit_line(board_t *b, const char *text)
{
    if (g_interactive && g_partial_shown) fputs("\r\033[K", stdout);
    if (g_tty_out)
        printf("%s%c| %s\033[0m\n", b->tag == 'A' ? "\033[1m" : "\033[36m", b->tag, text);
    else
        printf("%c| %s\n", b->tag, text);
    g_partial_shown = 0;
    if (g_interactive && A.line_len) {
        printf("\033[1mA| %.*s\033[0m", (int)A.line_len, A.line);
        g_partial_shown = 1;
    }
    fflush(stdout);
}

static void console_out(struct avr_irq_t *irq, uint32_t value, void *param)
{
    board_t *b = param;
    const char c = (char)value;
    (void)irq;

    if (c == '\r' || c == '\a') return;
    if (c == '\n') {
        b->line[b->line_len] = '\0';
        if (b == &A && g_interactive && g_partial_shown) {
            /* the line is already on screen, just finish it */
            fputs("\033[0m\n", stdout);
            fflush(stdout);
            g_partial_shown = 0;
        } else {
            emit_line(b, b->line);
        }
        b->line_len = 0;
        b->at_prompt = 0;
        return;
    }
    if (c == '\b') {
        if (b->line_len) b->line_len--;
        if (b == &A && g_interactive) { fputs("\b \b", stdout); fflush(stdout); }
        return;
    }
    if (b->line_len < sizeof b->line - 1) b->line[b->line_len++] = c;
    b->at_prompt = (b->line_len == 2 && b->line[0] == '>' && b->line[1] == ' ');
    if (b->at_prompt) b->ready = 1;

    if (b == &A && g_interactive) {
        if (!g_partial_shown) {
            printf("\033[1mA| %.*s", (int)b->line_len, b->line);
            g_partial_shown = 1;
        } else {
            putchar(c);
        }
        fflush(stdout);
    }
}

/* simavr models the USART receiver with a small FIFO that drains at its own
 * idea of the byte rate. Feeding it at our nominal 115200 overflowed it and
 * silently dropped typed characters (simavr logged "RX buffer overrun"), so
 * console input honours the XON/XOFF signals simavr raises, the same way a
 * terminal with flow control would. */
static void console_xon(struct avr_irq_t *irq, uint32_t value, void *param)
{
    (void)irq;
    (void)value;
    ((board_t *)param)->xoff = 0;
}

static void console_xoff(struct avr_irq_t *irq, uint32_t value, void *param)
{
    (void)irq;
    (void)value;
    ((board_t *)param)->xoff = 1;
}

/* A byte left one board's USART1: pass it through the channel to the other. */
static void link_out(struct avr_irq_t *irq, uint32_t value, void *param)
{
    board_t *from = param;
    channel_t *ch = from->tx_channel;
    uint8_t byte = (uint8_t)value;
    int bit;
    (void)irq;

    ch->bytes++;
    if (from->avr->cycle < ch->outage_until) { ch->cut++; return; }
    if (ch->drop > 0 && urand() < ch->drop) { ch->dropped++; return; }
    if (ch->ber > 0) {
        for (bit = 0; bit < 8; bit++) {
            if (urand() < ch->ber) { byte ^= (uint8_t)(1u << bit); ch->flipped_bits++; }
        }
    }
    avr_raise_irq(from->peer->link_in, byte);
}

static void board_load(board_t *b, const char *elf)
{
    elf_firmware_t fw;
    uint32_t flags = 0;

    memset(&fw, 0, sizeof fw);
    if (elf_read_firmware(elf, &fw) != 0) {
        fprintf(stderr, "cannot read %s\n", elf);
        exit(2);
    }
    b->avr = avr_make_mcu_by_name(MCU);
    if (!b->avr) {
        fprintf(stderr, "simavr has no %s core\n", MCU);
        exit(2);
    }
    avr_init(b->avr);
    b->avr->frequency = FREQ;
    b->avr->log = LOG_WARNING; /* surface simulator-side problems such as FIFO overruns */
    avr_load_firmware(b->avr, &fw);
    b->avr->frequency = FREQ; /* the ELF carries no .mmcu section */

    /* Don't let simavr print UART traffic itself. */
    avr_ioctl(b->avr, AVR_IOCTL_UART_GET_FLAGS('0'), &flags);
    flags &= ~(uint32_t)AVR_UART_FLAG_STDIO;
    avr_ioctl(b->avr, AVR_IOCTL_UART_SET_FLAGS('0'), &flags);
    avr_ioctl(b->avr, AVR_IOCTL_UART_GET_FLAGS('1'), &flags);
    flags &= ~(uint32_t)AVR_UART_FLAG_STDIO;
    avr_ioctl(b->avr, AVR_IOCTL_UART_SET_FLAGS('1'), &flags);

    avr_irq_register_notify(avr_io_getirq(b->avr, AVR_IOCTL_UART_GETIRQ('0'), UART_IRQ_OUTPUT),
                            console_out, b);
    avr_irq_register_notify(avr_io_getirq(b->avr, AVR_IOCTL_UART_GETIRQ('1'), UART_IRQ_OUTPUT),
                            link_out, b);
    avr_irq_register_notify(avr_io_getirq(b->avr, AVR_IOCTL_UART_GETIRQ('0'), UART_IRQ_OUT_XON),
                            console_xon, b);
    avr_irq_register_notify(avr_io_getirq(b->avr, AVR_IOCTL_UART_GETIRQ('0'), UART_IRQ_OUT_XOFF),
                            console_xoff, b);
    b->console_in = avr_io_getirq(b->avr, AVR_IOCTL_UART_GETIRQ('0'), UART_IRQ_INPUT);
    b->link_in = avr_io_getirq(b->avr, AVR_IOCTL_UART_GETIRQ('1'), UART_IRQ_INPUT);
}

/* Type queued console bytes at the console's line rate. */
static void pump_input(board_t *b)
{
    if (!input_pending(b) || b->xoff || b->avr->cycle < b->next_in) return;
    if (b == &A && !b->ready) return; /* a real board ignores keys before it boots */
    avr_raise_irq(b->console_in, b->inq[b->in_head]);
    b->in_head = (b->in_head + 1) % sizeof b->inq;
    b->next_in = b->avr->cycle + CONSOLE_BYTE_CYCLES;
}

static int step(void)
{
    board_t *b = (A.avr->cycle <= B.avr->cycle) ? &A : &B;
    const int st = avr_run(b->avr);
    if (st == cpu_Done || st == cpu_Crashed) {
        fprintf(stderr, "board %c stopped (state %d) at %.1f ms\n", b->tag, st, now_ms());
        return -1;
    }
    pump_input(b);
    return 0;
}

static void run_for_ms(double ms)
{
    const avr_cycle_count_t until = now_cycles() + (avr_cycle_count_t)(ms * FREQ / 1000.0);
    while (A.avr->cycle < until || B.avr->cycle < until)
        if (step() < 0) exit(3);
}

/* ------------------------------------------------------------ main loops */

static double wall_ms(const struct timespec *t0)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)(t.tv_sec - t0->tv_sec) * 1e3 + (double)(t.tv_nsec - t0->tv_nsec) / 1e6;
}

static void print_summary(const struct timespec *t0)
{
    const double w = wall_ms(t0), s = now_ms();
    fprintf(stderr,
            "sim: %.1f ms simulated in %.1f ms wall (%.2fx real time)\n"
            "link A->B: %lu bytes, %lu bits flipped, %lu dropped, %lu cut\n"
            "link B->A: %lu bytes, %lu bits flipped, %lu dropped, %lu cut\n",
            s, w, w > 0 ? s / w : 0.0, g_a2b.bytes, g_a2b.flipped_bits, g_a2b.dropped, g_a2b.cut,
            g_b2a.bytes, g_b2a.flipped_bits, g_b2a.dropped, g_b2a.cut);
}

static void directive(const char *d)
{
    double v;
    if (sscanf(d, "!ber %lf", &v) == 1) {
        g_a2b.ber = g_b2a.ber = v;
    } else if (sscanf(d, "!drop %lf", &v) == 1) {
        g_a2b.drop = g_b2a.drop = v;
    } else if (strcmp(d, "!clean") == 0) {
        g_a2b.ber = g_b2a.ber = g_a2b.drop = g_b2a.drop = 0;
        g_a2b.outage_until = g_b2a.outage_until = 0;
    } else if (sscanf(d, "!outage %lf", &v) == 1) {
        g_a2b.outage_until = g_b2a.outage_until =
            now_cycles() + (avr_cycle_count_t)(v * FREQ / 1000.0);
    } else if (sscanf(d, "!wait %lf", &v) == 1) {
        run_for_ms(v);
    } else if (strncmp(d, "!b ", 3) == 0) {
        queue_input(&B, d + 3, strlen(d + 3));
        queue_input(&B, "\r", 1);
    } else {
        fprintf(stderr, "unknown directive: %s\n", d);
        exit(2);
    }
    printf("#| %s  (t=%.1f ms)\n", d, now_ms());
    fflush(stdout);
}

static int run_script(FILE *f, double max_sim_ms)
{
    char buf[512];
    struct timespec t0;

    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (;;) {
        /* wait for A's prompt */
        while (!(A.at_prompt && !input_pending(&A))) {
            if (step() < 0) return 3;
            if (now_ms() > max_sim_ms) {
                fprintf(stderr, "timeout waiting for A's prompt at %.1f ms\n", now_ms());
                return 4;
            }
        }
        /* next non-directive line */
        for (;;) {
            size_t n;
            if (!fgets(buf, sizeof buf, f)) {
                run_for_ms(150); /* let both consoles drain */
                fclose(f);
                print_summary(&t0);
                return 0;
            }
            n = strlen(buf);
            while (n && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) buf[--n] = '\0';
            if (buf[0] == '#') continue;
            if (buf[0] == '!') { directive(buf); continue; }
            queue_input(&A, buf, n);
            queue_input(&A, "\r", 1);
            A.at_prompt = 0;
            break;
        }
    }
}

static int run_interactive(int realtime)
{
    struct timespec t0;
    unsigned long n = 0;

    if (isatty(STDIN_FILENO)) {
        struct termios raw;
        tcgetattr(STDIN_FILENO, &g_saved_tio);
        g_tio_saved = 1;
        atexit(restore_tty);
        signal(SIGINT, on_signal);
        signal(SIGTERM, on_signal);
        raw = g_saved_tio;
        raw.c_lflag &= (tcflag_t) ~(ICANON | ECHO);
        raw.c_cc[VMIN] = 0;
        raw.c_cc[VTIME] = 0;
        tcsetattr(STDIN_FILENO, TCSANOW, &raw);
        fprintf(stderr, "two simulated ATmega2560 boards running; you are on board A's console "
                        "(Ctrl-C to quit)\n");
    }
    fcntl(STDIN_FILENO, F_SETFL, fcntl(STDIN_FILENO, F_GETFL) | O_NONBLOCK);
    clock_gettime(CLOCK_MONOTONIC, &t0);

    for (;;) {
        if (step() < 0) return 3;
        if ((++n & 0x3FFF) == 0) {
            char buf[64];
            const ssize_t r = read(STDIN_FILENO, buf, sizeof buf);
            if (r > 0) {
                ssize_t i;
                for (i = 0; i < r; i++) {
                    if (buf[i] == '\n') buf[i] = '\r';
                    if (buf[i] == 0x04) { print_summary(&t0); return 0; } /* Ctrl-D */
                }
                queue_input(&A, buf, (size_t)r);
            }
            if (realtime) {
                const double ahead = now_ms() - wall_ms(&t0);
                if (ahead > 2.0) usleep((useconds_t)(ahead * 1000.0));
            }
        }
    }
}

int main(int argc, char **argv)
{
    const char *elf_a = NULL, *elf_b = NULL, *script = NULL;
    int realtime = 0, i;
    double max_sim = 600.0;

    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char *v = (i + 1 < argc) ? argv[i + 1] : NULL;
        if (!strcmp(a, "--a") && v) { elf_a = v; i++; }
        else if (!strcmp(a, "--b") && v) { elf_b = v; i++; }
        else if (!strcmp(a, "--script") && v) { script = v; i++; }
        else if (!strcmp(a, "--ber") && v) { g_a2b.ber = g_b2a.ber = atof(v); i++; }
        else if (!strcmp(a, "--drop") && v) { g_a2b.drop = g_b2a.drop = atof(v); i++; }
        else if (!strcmp(a, "--seed") && v) { g_rng_state = strtoull(v, NULL, 10) | 1; i++; }
        else if (!strcmp(a, "--max-sim") && v) { max_sim = atof(v); i++; }
        else if (!strcmp(a, "--realtime")) { realtime = 1; }
        else {
            fprintf(stderr, "usage: %s --a commander.elf --b evaluator.elf [--script F] "
                            "[--realtime] [--ber P] [--drop P] [--seed N] [--max-sim S]\n", argv[0]);
            return 2;
        }
    }
    if (!elf_a || !elf_b) {
        fprintf(stderr, "need --a and --b\n");
        return 2;
    }

    g_tty_out = isatty(STDOUT_FILENO);
    board_load(&A, elf_a);
    board_load(&B, elf_b);
    A.peer = &B;
    B.peer = &A;
    A.tx_channel = &g_a2b;
    B.tx_channel = &g_b2a;

    if (script) {
        FILE *f = fopen(script, "r");
        if (!f) {
            perror(script);
            return 2;
        }
        return run_script(f, max_sim * 1000.0);
    }
    if (!isatty(STDIN_FILENO)) return run_script(stdin, max_sim * 1000.0); /* piped input */
    g_interactive = g_tty_out;
    return run_interactive(realtime);
}
