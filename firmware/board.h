/*
 * board.h - hardware configuration for the ATmega2560 (Arduino Mega 2560).
 *
 *   USART0  console (USB serial on the Mega)   115200 8N1
 *   USART1  inter-board link, pins 18 (TX1) / 19 (RX1)   38400 8N1
 *
 * Wiring between the two boards (both 5 V logic, so no level shifting):
 *   A pin 18 (TX1) -> B pin 19 (RX1)
 *   A pin 19 (RX1) <- B pin 18 (TX1)
 *   A GND          -- B GND
 */
#ifndef BOARD_H
#define BOARD_H

#include <stdint.h>

#ifndef F_CPU
#define F_CPU 16000000UL
#endif

#define CONSOLE_BAUD 115200UL
#define LINK_BAUD 38400UL

#define FW_VERSION "1.0"

/* Reset cause captured before the C runtime starts (MCUSR bits). */
extern uint8_t g_reset_flags;

void board_init(void);           /* clocks, UARTs, watchdog; enables interrupts */
const char *board_reset_cause(void);
uint16_t board_stack_free(void); /* bytes of stack never touched since reset */
uint16_t board_ram_static(void); /* .data + .bss size */

#endif
