/* clock.c for the RP2350: the chip's own 64-bit microsecond timer does both jobs. */
#include "clock.h"

#include "hardware/timer.h"

void clock_init(void) {}

uint32_t clock_millis(void) { return (uint32_t)(time_us_64() / 1000u); }

uint16_t clock_micros16(void) { return (uint16_t)time_us_32(); }
