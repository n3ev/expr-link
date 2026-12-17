/*
 * clock.h - time bases.
 *   Timer0: CTC, 1 kHz interrupt -> millisecond counter for link timeouts.
 *   Timer1: free-running, clk/64 = 4 us per tick, no interrupt -> cheap
 *           microsecond stopwatch for measuring evaluation time.
 */
#ifndef CLOCK_H
#define CLOCK_H

#include <stdint.h>

void clock_init(void);
uint32_t clock_millis(void);
/* Microseconds modulo 2^16 (wraps every 65.5 ms); use for short intervals. */
uint16_t clock_micros16(void);

#endif
