/*
 * uart.c for the RP2350. Same interface as the ATmega2560 driver.
 *
 * Link: UART1 with 256-byte rings, filled and drained by its interrupt. It
 * works on the registers, like the ATmega2560 driver, instead of the SDK's own.
 *
 * Console: USB. There's no terminal for the first seconds after power-on, so
 * output waits in a ring until one connects, and the oldest text goes first
 * when it fills up. A slow or missing PC can't stall the link.
 */
#include "uart.h"

#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "hardware/irq.h"
#include "hardware/resets.h"
#include "hardware/structs/uart.h"
#include "hardware/sync.h"
#include "pico/stdio.h"
#include "pico/stdio_usb.h"

#define LINK uart1_hw
#define LINK_TX_PIN 4
#define LINK_RX_PIN 5

#define WAITING 1024 /* power of two */

static struct {
    volatile uint8_t rx[256], tx[256];
    volatile uint8_t rx_head, rx_tail, tx_head, tx_tail;
    volatile uart_stats_t stats;
} s_link;

static struct {
    char buf[WAITING];
    uint16_t head, len;
} s_wait;

/* Interrupts off, or called from the ISR. The TX interrupt only fires when the
 * FIFO drains past a level, so the FIFO has to be filled first. */
static void tx_fill(void)
{
    while (s_link.tx_head != s_link.tx_tail && !(LINK->fr & UART_UARTFR_TXFF_BITS)) {
        LINK->dr = s_link.tx[s_link.tx_tail];
        s_link.tx_tail = (uint8_t)(s_link.tx_tail + 1);
    }
    if (s_link.tx_head != s_link.tx_tail)
        hw_set_bits(&LINK->imsc, UART_UARTIMSC_TXIM_BITS);
    else
        hw_clear_bits(&LINK->imsc, UART_UARTIMSC_TXIM_BITS);
}

static void link_isr(void)
{
    while (!(LINK->fr & UART_UARTFR_RXFE_BITS)) {
        const uint32_t dr = LINK->dr; /* the byte and its error bits together */
        const uint8_t next = (uint8_t)(s_link.rx_head + 1);
        if (dr & UART_UARTDR_FE_BITS) s_link.stats.framing_errors++;
        if (dr & UART_UARTDR_OE_BITS) s_link.stats.overruns++;
        if (dr & UART_UARTDR_PE_BITS) s_link.stats.parity_errors++;
        if (next == s_link.rx_tail) {
            s_link.stats.rx_dropped++;
            continue;
        }
        s_link.rx[s_link.rx_head] = (uint8_t)dr;
        s_link.rx_head = next;
    }
    tx_fill();
}

void uart_init(uart_id_t id, uint32_t baud)
{
    uint32_t div;
    if (id == UART_CONSOLE) return; /* USB has no baud rate */

    reset_block_num(RESET_UART1);
    unreset_block_num_wait_blocking(RESET_UART1);

    /* Divisor in 1/64ths, rounded. At 150 MHz, 38400 baud is within 0.01%. */
    div = (uint32_t)((8ull * clock_get_hz(clk_peri) / baud + 1) / 2);
    LINK->ibrd = div >> 6;
    LINK->fbrd = div & 0x3F;
    LINK->lcr_h = (3u << UART_UARTLCR_H_WLEN_LSB) | UART_UARTLCR_H_FEN_BITS; /* 8N1 */
    LINK->ifls = 0; /* interrupt when RX is 1/8 full and when TX is down to 1/8 */
    LINK->imsc = UART_UARTIMSC_RXIM_BITS | UART_UARTIMSC_RTIM_BITS;
    LINK->cr = UART_UARTCR_UARTEN_BITS | UART_UARTCR_TXE_BITS | UART_UARTCR_RXE_BITS;

    /* An idle line is high. The pull-up keeps it there if a wire comes off. */
    gpio_pull_up(LINK_RX_PIN);
    gpio_set_function(LINK_TX_PIN, GPIO_FUNC_UART);
    gpio_set_function(LINK_RX_PIN, GPIO_FUNC_UART);

    irq_set_exclusive_handler(UART1_IRQ, link_isr);
    irq_set_enabled(UART1_IRQ, true);
}

static void console_pump(void)
{
    while (s_wait.len && stdio_usb_connected()) {
        putchar_raw(s_wait.buf[(s_wait.head - s_wait.len) & (WAITING - 1)]);
        s_wait.len--;
    }
}

void uart_putc(uart_id_t id, char c)
{
    if (id == UART_CONSOLE) {
        s_wait.buf[s_wait.head++ & (WAITING - 1)] = c;
        if (s_wait.len < WAITING) s_wait.len++;
        console_pump();
        return;
    }
    const uint8_t next = (uint8_t)(s_link.tx_head + 1);
    while (next == s_link.tx_tail) tight_loop_contents(); /* full: the ISR is draining it */
    s_link.tx[s_link.tx_head] = (uint8_t)c;
    s_link.tx_head = next;
    const uint32_t irq = save_and_disable_interrupts();
    tx_fill();
    restore_interrupts(irq);
}

void uart_write(uart_id_t id, const uint8_t *data, size_t len)
{
    while (len--) uart_putc(id, (char)*data++);
}

int uart_getc(uart_id_t id)
{
    if (id == UART_CONSOLE) {
        const int c = getchar_timeout_us(0);
        return c < 0 ? -1 : c;
    }
    if (s_link.rx_head == s_link.rx_tail) return -1;
    const uint8_t b = s_link.rx[s_link.rx_tail];
    s_link.rx_tail = (uint8_t)(s_link.rx_tail + 1);
    return b;
}

void uart_flush(uart_id_t id)
{
    if (id == UART_CONSOLE) {
        console_pump();
        return;
    }
    while (s_link.tx_head != s_link.tx_tail || (LINK->fr & UART_UARTFR_BUSY_BITS)) tight_loop_contents();
}

uart_stats_t uart_stats(uart_id_t id)
{
    uart_stats_t s = {0};
    if (id == UART_LINK) {
        const uint32_t irq = save_and_disable_interrupts();
        s.framing_errors = s_link.stats.framing_errors;
        s.overruns = s_link.stats.overruns;
        s.parity_errors = s_link.stats.parity_errors;
        s.rx_dropped = s_link.stats.rx_dropped;
        restore_interrupts(irq);
    }
    return s;
}
