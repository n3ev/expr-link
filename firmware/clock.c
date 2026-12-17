#include "clock.h"

#include <avr/interrupt.h>
#include <avr/io.h>
#include <util/atomic.h>

#include "board.h"

static volatile uint32_t s_millis;

ISR(TIMER0_COMPA_vect) { s_millis++; }

void clock_init(void)
{
    /* Timer0: CTC mode, prescaler 64 -> 250 kHz, compare at 249 -> 1 kHz */
    TCCR0A = (uint8_t)(1 << WGM01);
    TCCR0B = (uint8_t)((1 << CS01) | (1 << CS00));
    OCR0A = (uint8_t)(F_CPU / 64UL / 1000UL - 1UL);
    TIMSK0 = (uint8_t)(1 << OCIE0A);

    /* Timer1: normal mode, prescaler 64 -> 4 us per tick */
    TCCR1A = 0;
    TCCR1B = (uint8_t)((1 << CS11) | (1 << CS10));
}

uint32_t clock_millis(void)
{
    uint32_t m;
    ATOMIC_BLOCK(ATOMIC_RESTORESTATE) { m = s_millis; } /* 4-byte read is not atomic on AVR */
    return m;
}

uint16_t clock_micros16(void)
{
    uint16_t t;
    ATOMIC_BLOCK(ATOMIC_RESTORESTATE) { t = TCNT1; } /* 16-bit read uses the TEMP register */
    /* 65536 ticks * 4 us = 2^18 us, a multiple of 2^16, so this stays a
     * continuous counter modulo 2^16 across the timer wrap. */
    return (uint16_t)(t << 2);
}
