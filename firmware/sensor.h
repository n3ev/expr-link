/*
 * sensor.h - optional INA219 on board B. It measures the current going to
 * board B's screen. The Mega build has none, so there these do nothing.
 */
#ifndef SENSOR_H
#define SENSOR_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool found;
    int16_t ma_x10;      /* current in tenths of a milliamp */
    uint16_t millivolts; /* voltage at the screen */
} sensor_t;

#ifdef __AVR__
static inline bool sensor_poll(sensor_t *s) { (void)s; return false; }
#else
/* Call every main loop. Never waits. True when *s has changed or been measured again. */
bool sensor_poll(sensor_t *s);
#endif

#endif
