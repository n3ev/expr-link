/*
 * evaluator_main.c - board B.
 *
 * Waits for EVAL_REQ packets on the link (USART1), evaluates them, replies,
 * and logs each request on its own console (USART0). The reply is sent before
 * the log line is printed so console speed never adds link latency.
 * B's console accepts two commands:
 *   stats   print counters
 *   hang    fault injection: stop kicking the watchdog. The watchdog resets
 *           the board after ~1 s; used to test recovery end to end.
 */
#include "board.h"
#include "clock.h"
#include "console.h"
#include "link_port.h"
#include "platform.h"
#include "screen.h"
#include "sensor.h"
#include "uart.h"

static responder_t s_resp;
static line_t s_line;
static sensor_t s_sensor;

static void log_event(const responder_event_t *ev)
{
    const packet_t *req = ev->req;
    con_puts_P(PSTR("[seq "));
    con_u32(req->seq);
    con_puts_P(PSTR("] "));
    if (!ev->fresh) {
        con_puts_P(PSTR("retransmission, re-sent cached reply\r\n"));
        return;
    }
    con_putn((const char *)req->payload, req->len);
    if (ev->rsp.status == EXPR_OK) {
        con_puts_P(PSTR(" = "));
        con_num(ev->rsp.value);
    } else {
        con_puts_P(PSTR(" -> error at "));
        con_u32(ev->rsp.pos);
        con_puts_P(PSTR(": "));
        con_puts(expr_strerror((expr_status_t)ev->rsp.status));
    }
    con_puts_P(PSTR("  ("));
    con_u32(ev->rsp.eval_us);
    con_puts_P(PSTR(" us)\r\n"));
}

static void print_stats(void)
{
    const uart_stats_t u = uart_stats(UART_LINK);
    const proto_rx_stats_t *rx = &s_resp.rx.stats;
    con_puts_P(PSTR("evaluated ")); con_u32(s_resp.stats.evaluated);
    con_puts_P(PSTR(", duplicates ")); con_u32(s_resp.stats.duplicates);
    con_puts_P(PSTR(", pings ")); con_u32(s_resp.stats.pings);
    con_puts_P(PSTR("\r\nframes ok ")); con_u32(rx->packets);
    con_puts_P(PSTR(", crc err ")); con_u32(rx->crc_errors);
    con_puts_P(PSTR(", cobs err ")); con_u32(rx->cobs_errors);
    con_puts_P(PSTR(", len err ")); con_u32(rx->length_errors);
    con_puts_P(PSTR(", overflow ")); con_u32(rx->overflows);
    con_puts_P(PSTR("\r\nuart framing err ")); con_u32(u.framing_errors);
    con_puts_P(PSTR(", overruns ")); con_u32(u.overruns);
    con_puts_P(PSTR(", rx dropped ")); con_u32(u.rx_dropped);
    con_puts_P(PSTR("\r\nstatic RAM ")); con_u32(board_ram_static());
    con_puts_P(PSTR(" B, stack never used ")); con_u32(board_stack_free());
    con_puts_P(PSTR(" B, uptime ")); con_u32(clock_millis());
    con_puts_P(PSTR(" ms\r\n"));
    if (screen_status()) {
        con_puts_P(PSTR("screen "));
        con_puts(screen_status());
        con_nl();
    }
    if (s_sensor.found) {
        const int16_t t = s_sensor.ma_x10;
        const uint32_t size = (uint32_t)(t < 0 ? -(int32_t)t : t);
        con_puts_P(PSTR("screen current "));
        if (t < 0) con_putc('-');
        con_u32(size / 10);
        con_putc('.');
        con_u32(size % 10);
        con_puts_P(PSTR(" mA at "));
        con_u32(s_sensor.millivolts);
        con_puts_P(PSTR(" mV\r\n"));
    }
}

int main(void)
{
    responder_event_t ev;

    board_init();
    responder_init(&s_resp, &g_link_io);
    line_reset(&s_line);

    con_puts_P(PSTR("\r\nexpr-link evaluator (board B) fw " FW_VERSION
                    " | link " LINK_NAME " 38400 8N1 | reset: "));
    con_puts(board_reset_cause());
    con_puts_P(PSTR("\r\nwaiting for requests\r\n"));
    screen_boot("board B", strcmp_P(board_reset_cause(), PSTR("watchdog")) == 0
                               ? "restarted by watchdog" : "waiting for A");

    for (;;) {
        platform_kick();
        if (responder_poll(&s_resp, &ev)) {
            screen_answer(&ev);
            log_event(&ev);
        }
        if (sensor_poll(&s_sensor)) screen_current(&s_sensor);
        if (line_feed(&s_line, uart_getc(UART_CONSOLE))) {
            if (strcmp_P(s_line.buf, PSTR("stats")) == 0) {
                print_stats();
            } else if (strcmp_P(s_line.buf, PSTR("hang")) == 0) {
                con_puts_P(PSTR("hanging on purpose; watchdog should reset me\r\n"));
                for (;;) {
                }
            }
            line_reset(&s_line);
        }
    }
}
