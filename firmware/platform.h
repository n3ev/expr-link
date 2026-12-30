/*
 * platform.h - what the two main programs need that differs between chips.
 *
 *   ATmega2560   strings stay in flash through PSTR(), watchdog from avr-libc
 *   RP2350       flash is memory mapped, so the _P functions are the plain ones
 *
 * platform_kick() runs once per main loop: it feeds the watchdog and, on the
 * Pico, passes on console output that was waiting for a terminal and updates the screen.
 */
#ifndef PLATFORM_H
#define PLATFORM_H

#include <string.h>

#ifdef __AVR__

#include <avr/pgmspace.h>
#include <avr/wdt.h>

#define platform_kick() wdt_reset()
#define LINK_NAME "USART1"

#else

#define PSTR(s) (s)
#define pgm_read_byte(p) (*(const char *)(p))
#define strlen_P strlen
#define strcmp_P strcmp
#define strncmp_P strncmp

void platform_kick(void);
#define LINK_NAME "UART1 (GP4/GP5)"

#endif
#endif
