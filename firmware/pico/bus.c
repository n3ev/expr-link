#include "bus.h"

#include "hardware/gpio.h"
#include "hardware/timer.h"

/* A reset in the middle of a byte can leave the device holding SDA low. Nine
 * clocks make it let go. */
static void free_bus(unsigned sda, unsigned scl)
{
    gpio_init(sda);
    gpio_init(scl);
    gpio_pull_up(sda);
    gpio_pull_up(scl);
    for (int i = 0; i < 9; i++) {
        gpio_set_dir(scl, GPIO_OUT); /* output value is 0 after gpio_init */
        busy_wait_us_32(5);
        gpio_set_dir(scl, GPIO_IN);
        busy_wait_us_32(5);
    }
}

void bus_start(i2c_inst_t *i2c, unsigned sda, unsigned scl, uint32_t hz, uint8_t addr)
{
    free_bus(sda, scl);
    i2c_init(i2c, hz);
    gpio_set_function(sda, GPIO_FUNC_I2C);
    gpio_set_function(scl, GPIO_FUNC_I2C);
    i2c->hw->enable = 0;
    i2c->hw->tar = addr;
    i2c->hw->enable = 1;
}
