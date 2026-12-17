#include "uart.h"

#include <avr/interrupt.h>
#include <avr/io.h>
#include <util/atomic.h>

#include "board.h"

/* 256-entry rings indexed by uint8_t: wrap-around is free and a single-byte
 * index can be read atomically by both ISR and main loop. */
typedef struct {
    volatile uint8_t rx[256];
    volatile uint8_t tx[256];
    volatile uint8_t rx_head, rx_tail;
    volatile uint8_t tx_head, tx_tail;
    volatile uart_stats_t stats;
} uart_state_t;

static uart_state_t s_uart[2];

/* Per-instance register map, so one implementation serves both USARTs. */
typedef struct {
    volatile uint8_t *ucsra, *ucsrb, *ucsrc, *udr;
    volatile uint16_t *ubrr;
} uart_regs_t;

static const uart_regs_t s_regs[2] = {
    {&UCSR0A, &UCSR0B, &UCSR0C, &UDR0, &UBRR0},
    {&UCSR1A, &UCSR1B, &UCSR1C, &UDR1, &UBRR1},
};

/* Bit positions are identical for USART0..3 on the ATmega2560. */
#define B_RXC  RXC0
#define B_UDRE UDRE0
#define B_FE   FE0
#define B_DOR  DOR0
#define B_UPE  UPE0
#define B_U2X  U2X0
#define B_RXCIE RXCIE0
#define B_UDRIE UDRIE0
#define B_RXEN RXEN0
#define B_TXEN TXEN0
#define B_UCSZ0 UCSZ00
#define B_UCSZ1 UCSZ01

void uart_init(uart_id_t id, uint32_t baud)
{
    const uart_regs_t *r = &s_regs[id];
    /* Double-speed mode (8 samples/bit) halves the divisor step. At 16 MHz
     * the console's 115200 baud comes out +2.1% fast with U2X and -3.5% slow
     * without it; a receiver only tolerates a few percent in total. The link's
     * 38400 baud is +0.16% either way, which is one reason it was chosen. */
    const uint16_t ubrr = (uint16_t)((F_CPU + 4UL * baud) / (8UL * baud) - 1UL);
    s_uart[id].rx_head = s_uart[id].rx_tail = 0;
    s_uart[id].tx_head = s_uart[id].tx_tail = 0;
    *r->ubrr = ubrr;
    *r->ucsra = (uint8_t)(1 << B_U2X);
    *r->ucsrc = (uint8_t)((1 << B_UCSZ1) | (1 << B_UCSZ0)); /* 8N1 */
    *r->ucsrb = (uint8_t)((1 << B_RXEN) | (1 << B_TXEN) | (1 << B_RXCIE));
}

static inline void rx_isr(uart_id_t id)
{
    const uart_regs_t *r = &s_regs[id];
    uart_state_t *u = &s_uart[id];
    const uint8_t status = *r->ucsra; /* must be read before UDR */
    const uint8_t data = *r->udr;
    const uint8_t next = (uint8_t)(u->rx_head + 1);

    if (status & (1 << B_FE)) u->stats.framing_errors++;
    if (status & (1 << B_DOR)) u->stats.overruns++;
    if (status & (1 << B_UPE)) u->stats.parity_errors++;
    if (next == u->rx_tail) {
        u->stats.rx_dropped++;
        return;
    }
    u->rx[u->rx_head] = data;
    u->rx_head = next;
}

static inline void udre_isr(uart_id_t id)
{
    const uart_regs_t *r = &s_regs[id];
    uart_state_t *u = &s_uart[id];
    if (u->tx_head == u->tx_tail) {
        *r->ucsrb &= (uint8_t)~(1 << B_UDRIE); /* nothing left: stop interrupting */
        return;
    }
    *r->udr = u->tx[u->tx_tail];
    u->tx_tail = (uint8_t)(u->tx_tail + 1);
}

ISR(USART0_RX_vect) { rx_isr(UART_CONSOLE); }
ISR(USART1_RX_vect) { rx_isr(UART_LINK); }
ISR(USART0_UDRE_vect) { udre_isr(UART_CONSOLE); }
ISR(USART1_UDRE_vect) { udre_isr(UART_LINK); }

void uart_putc(uart_id_t id, char c)
{
    uart_state_t *u = &s_uart[id];
    const uint8_t next = (uint8_t)(u->tx_head + 1);
    while (next == u->tx_tail) {
        /* buffer full: wait for the ISR to drain one byte */
    }
    u->tx[u->tx_head] = (uint8_t)c;
    u->tx_head = next;
    *s_regs[id].ucsrb |= (uint8_t)(1 << B_UDRIE);
}

void uart_write(uart_id_t id, const uint8_t *data, size_t len)
{
    size_t i;
    for (i = 0; i < len; i++) uart_putc(id, (char)data[i]);
}

int uart_getc(uart_id_t id)
{
    uart_state_t *u = &s_uart[id];
    uint8_t b;
    if (u->rx_head == u->rx_tail) return -1;
    b = u->rx[u->rx_tail];
    u->rx_tail = (uint8_t)(u->rx_tail + 1);
    return b;
}

void uart_flush(uart_id_t id)
{
    while (s_uart[id].tx_head != s_uart[id].tx_tail) {
    }
}

uart_stats_t uart_stats(uart_id_t id)
{
    uart_stats_t s;
    ATOMIC_BLOCK(ATOMIC_RESTORESTATE)
    {
        s.framing_errors = s_uart[id].stats.framing_errors;
        s.overruns = s_uart[id].stats.overruns;
        s.parity_errors = s_uart[id].stats.parity_errors;
        s.rx_dropped = s_uart[id].stats.rx_dropped;
    }
    return s;
}
