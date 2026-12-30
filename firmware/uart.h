/*
 * uart.h - interrupt-driven serial driver with ring buffers. uart.c drives the
 * ATmega2560 and pico/uart.c the RP2350. The numbers below are the ATmega's.
 *
 * RX: the receive ISR moves every byte into a 256-byte ring buffer, so bytes
 * keep arriving while the main loop is busy (e.g. while board B evaluates).
 * The hardware itself only buffers 2 bytes, so a polled driver would overrun
 * after ~0.5 ms at 38400 baud.
 * TX: writes go into a ring buffer drained by the data-register-empty ISR;
 * the caller only blocks if the buffer is full.
 */
#ifndef UART_H
#define UART_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint16_t framing_errors;  /* FE: bad stop bit (noise, baud mismatch) */
    uint16_t overruns;        /* DOR: hardware FIFO overrun (ISR too late) */
    uint16_t parity_errors;   /* UPE */
    uint16_t rx_dropped;      /* software ring buffer full */
} uart_stats_t;

#ifndef __AVR__
#define uart_init board_uart_init /* the Pico SDK has its own uart_init() */
#endif

typedef enum { UART_CONSOLE = 0, UART_LINK = 1 } uart_id_t;

void uart_init(uart_id_t id, uint32_t baud);
void uart_write(uart_id_t id, const uint8_t *data, size_t len);
void uart_putc(uart_id_t id, char c);
int uart_getc(uart_id_t id); /* -1 if no byte waiting */
void uart_flush(uart_id_t id); /* wait until everything has been sent */
uart_stats_t uart_stats(uart_id_t id);

#endif
