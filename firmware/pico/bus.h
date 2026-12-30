/* bus.h - start an I2C bus with one device on it. */
#ifndef BUS_H
#define BUS_H

#include <stdint.h>

#include "hardware/i2c.h"

void bus_start(i2c_inst_t *i2c, unsigned sda, unsigned scl, uint32_t hz, uint8_t addr);

#endif
