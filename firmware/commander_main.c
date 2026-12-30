/*
 * commander_main.c - board A.
 *
 * Reads expressions typed on the console (USART0), sends each to board B
 * over the link (USART1) and prints the result B sends back.
 *
 * Superloop, no RTOS: every iteration services the console, drives the link
 * state machine (which handles timeouts and retransmission) and kicks the
 * watchdog. Nothing in the loop blocks for longer than one UART byte.
 */
#include "board.h"
#include "clock.h"
#include "console.h"
#include "link_port.h"
#include "platform.h"
#include "screen.h"
#include "uart.h"

static commander_t s_cmd;
static line_t s_line;
static bool s_verbose;
static uint32_t s_last_rtt_ms;
static uint16_t s_last_eval_us;

static void prompt(void) { con_puts_P(PSTR("> ")); }

static bool is_cmd(const char *s, uint8_t n, const char *cmd_P)
{
    return n == strlen_P(cmd_P) && strncmp_P(s, cmd_P, n) == 0;
}

static void print_help(void)
{
    con_puts_P(PSTR(
        "Type an expression and press Enter; board B evaluates it.\r\n"
        "  operators: + - * / ^ ( )   unary minus   e.g. -sqrt(2+4.25*8)\r\n"
        "  functions: sqrt abs sin cos tan ln log exp   constants: pi e\r\n"
        "commands:\r\n"
        "  ping     check the link to board B\r\n"
        "  stats    link, UART and memory statistics\r\n"
        "  verbose  toggle per-request details (seq, sends, round trip, eval time)\r\n"
        "  help     this text\r\n"));
}

static void stat_line(const char *label_P, uint32_t v)
{
    con_puts_P(label_P);
    con_u32(v);
    con_nl();
}

static void print_stats(void)
{
    const uart_stats_t u = uart_stats(UART_LINK);
    const proto_rx_stats_t *rx = &s_cmd.rx.stats;
    stat_line(PSTR("requests ........ "), s_cmd.stats.requests);
    stat_line(PSTR("  answered ...... "), s_cmd.stats.ok);
    stat_line(PSTR("  failed ........ "), s_cmd.stats.failed);
    stat_line(PSTR("  retransmits ... "), s_cmd.stats.retransmits);
    stat_line(PSTR("  stale replies . "), s_cmd.stats.stale);
    stat_line(PSTR("frames received . "), rx->packets);
    stat_line(PSTR("  crc errors .... "), rx->crc_errors);
    stat_line(PSTR("  cobs errors ... "), rx->cobs_errors);
    stat_line(PSTR("  length errors . "), rx->length_errors);
    stat_line(PSTR("  overflows ..... "), rx->overflows);
    stat_line(PSTR("uart framing err  "), u.framing_errors);
    stat_line(PSTR("uart overruns ... "), u.overruns);
    stat_line(PSTR("last rtt (ms) ... "), s_last_rtt_ms);
    stat_line(PSTR("last eval (us) .. "), s_last_eval_us);
    stat_line(PSTR("static RAM (B) .. "), board_ram_static());
    stat_line(PSTR("stack unused (B)  "), board_stack_free());
    stat_line(PSTR("uptime (ms) ..... "), clock_millis());
    if (screen_status()) {
        con_puts_P(PSTR("screen .......... "));
        con_puts(screen_status());
        con_nl();
    }
}

static void handle_line(void)
{
    const char *s = s_line.buf;
    uint8_t n = s_line.len;

    while (n && *s == ' ') { s++; n--; }       /* trim */
    while (n && s[n - 1] == ' ') n--;

    if (s_line.overflow || n > EXPR_MAX_LEN) {
        con_puts_P(PSTR("error: expression too long (max "));
        con_u32(EXPR_MAX_LEN);
        con_puts_P(PSTR(" characters)\r\n"));
    } else if (n == 0) {
        /* just reprint the prompt */
    } else if (is_cmd(s, n, PSTR("help"))) {
        print_help();
    } else if (is_cmd(s, n, PSTR("stats"))) {
        print_stats();
    } else if (is_cmd(s, n, PSTR("verbose"))) {
        s_verbose = !s_verbose;
        con_puts_P(s_verbose ? PSTR("verbose on\r\n") : PSTR("verbose off\r\n"));
    } else if (is_cmd(s, n, PSTR("ping"))) {
        commander_send_ping(&s_cmd);
        screen_sent(s, n);
        return; /* prompt comes back with the reply */
    } else {
        /* Send the line exactly as typed (minus outer spaces) so error
         * positions reported by B line up with what is on screen. */
        commander_send_eval(&s_cmd, s, n);
        screen_sent(s, n);
        return;
    }
    prompt();
}

static void print_details(const link_event_t *ev)
{
    con_puts_P(PSTR("   [seq "));
    con_u32(ev->seq);
    con_puts_P(PSTR(", "));
    con_u32(ev->attempts);
    con_puts_P(ev->attempts == 1 ? PSTR(" send, rtt ") : PSTR(" sends, rtt "));
    con_u32(ev->rtt_ms);
    con_puts_P(PSTR(" ms"));
    if (ev->type == LINK_EV_RESULT) {
        con_puts_P(PSTR(", eval "));
        con_u32(ev->rsp.eval_us);
        con_puts_P(PSTR(" us"));
    }
    con_putc(']');
}

static void handle_event(const link_event_t *ev)
{
    s_last_rtt_ms = ev->rtt_ms;
    screen_reply(ev);
    switch (ev->type) {
    case LINK_EV_RESULT:
        s_last_eval_us = ev->rsp.eval_us;
        if (ev->rsp.status == EXPR_OK) {
            con_puts_P(PSTR("= "));
            con_num(ev->rsp.value);
        } else {
            /* caret under the offending character: "> " prompt is 2 wide,
             * plus any leading spaces that were trimmed before sending */
            const char *p = s_line.buf;
            uint8_t lead = 0;
            while (*p == ' ') { p++; lead++; }
            con_spaces((uint8_t)(2 + lead + ev->rsp.pos));
            con_puts_P(PSTR("^\r\nerror: "));
            con_puts(expr_strerror((expr_status_t)ev->rsp.status));
        }
        if (ev->attempts > 1 && !s_verbose) {
            con_puts_P(PSTR("   (retransmitted "));
            con_u32(ev->attempts - 1u);
            con_puts_P(ev->attempts == 2 ? PSTR(" time)") : PSTR(" times)"));
        }
        break;
    case LINK_EV_PONG:
        con_puts_P(PSTR("evaluator online: protocol v"));
        con_u32(ev->peer_version);
        con_puts_P(PSTR(", max "));
        con_u32(ev->peer_max_len);
        con_puts_P(PSTR(" chars"));
        break;
    case LINK_EV_FAILED:
        con_puts_P(PSTR("error: no reply from board B after "));
        con_u32(ev->attempts);
        con_puts_P(PSTR(" attempts (check wiring / power)"));
        break;
    }
    if (s_verbose) print_details(ev);
    con_nl();
}

int main(void)
{
    link_event_t ev;

    board_init();
    commander_init(&s_cmd, &g_link_io, 0);
    line_reset(&s_line);

    con_puts_P(PSTR("\r\nexpr-link commander (board A) fw " FW_VERSION
                    " | link " LINK_NAME " 38400 8N1 | reset: "));
    con_puts(board_reset_cause());
    con_nl();

    /* Probe the evaluator once at start-up so a wiring problem shows up
     * immediately rather than on the first calculation. */
    screen_boot("board A", "looking for board B");
    con_puts_P(PSTR("checking link... "));
    commander_send_ping(&s_cmd);
    for (;;) {
        platform_kick();
        if (commander_poll(&s_cmd, &ev)) {
            handle_event(&ev);
            break;
        }
    }
    con_puts_P(PSTR("type an expression, or 'help'\r\n"));
    prompt();

    for (;;) {
        platform_kick();
        if (commander_busy(&s_cmd)) {
            if (commander_poll(&s_cmd, &ev)) {
                handle_event(&ev);
                line_reset(&s_line);
                prompt();
            }
        } else {
            /* Typed-ahead characters wait in the UART ring buffer while a
             * request is in flight, then get processed here. */
            const uint8_t before = s_line.len;
            if (line_feed(&s_line, uart_getc(UART_CONSOLE))) {
                handle_line();
                if (!commander_busy(&s_cmd)) line_reset(&s_line);
            } else if (s_line.len != before) {
                screen_typing(s_line.buf, s_line.len);
            }
            /* Drain the link even when idle so late duplicates are counted
             * and never pile up in the ring buffer. */
            (void)commander_poll(&s_cmd, &ev);
        }
    }
}
