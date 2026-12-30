/*
 * sensor.c - INA219 on I2C1, 100 kHz, address 0x40.
 *
 *   SDA  pin 24 (GP18)      GND   pin 28
 *   SCL  pin 25 (GP19)      VIN   pin 36 (3V3)
 *   VIN+ pin 36 (3V3)       VIN-  the screen's VCC
 *
 * It has its own bus, so trouble here can't reach the screen. Each transfer
 * fits in the I2C chip's queue, so sensor_poll() starts one and collects it on
 * a later call. The settings are written again after every reading, in case the
 * sensor lost power in between.
 */
#include "sensor.h"

#include "bus.h"
#include "clock.h"

#define PIN_SDA 18
#define PIN_SCL 19
#define ADDR 0x40
#define EVERY_MS 500u
#define RETRY_MS 1000u
#define STUCK_MS 100u

#define REG_CONFIG 0x00
#define REG_SHUNT 0x01 /* 10 uV a step. Across the 0.1 ohm resistor that is 0.1 mA */
#define REG_BUS 0x02   /* 4 mV a step, from bit 3 up */

/* Up to 400 mA and 16 V, each reading the average of 128 (takes 136 ms). The
 * average matters: a screen draws its current in short bursts. */
#define CONFIG 0x07FFu

#define READ I2C_IC_DATA_CMD_CMD_BITS
#define STOP I2C_IC_DATA_CMD_STOP_BITS
#define RESTART I2C_IC_DATA_CMD_RESTART_BITS

static enum { LOST, CONFIGURE, MEASURING, SHUNT, BUS } s_step = LOST;
static uint32_t s_at; /* when this step began, or when to try again */
static int16_t s_shunt;

static void begin(uint32_t now)
{
    (void)i2c1->hw->clr_stop_det;
    s_at = now;
}

static void configure(uint32_t now)
{
    begin(now);
    i2c1->hw->data_cmd = REG_CONFIG;
    i2c1->hw->data_cmd = CONFIG >> 8;
    i2c1->hw->data_cmd = (CONFIG & 0xFFu) | STOP;
    s_step = CONFIGURE;
}

static void ask(uint8_t reg, uint32_t now)
{
    begin(now);
    i2c1->hw->data_cmd = reg;
    i2c1->hw->data_cmd = READ | RESTART;
    i2c1->hw->data_cmd = READ | STOP;
}

static uint16_t answer(void)
{
    const uint32_t high = i2c1->hw->data_cmd & 0xFFu;
    return (uint16_t)(high << 8 | (i2c1->hw->data_cmd & 0xFFu));
}

bool sensor_poll(sensor_t *s)
{
    const uint32_t now = clock_millis();

    if (s_step == LOST) {
        if ((int32_t)(now - s_at) >= 0) {
            bus_start(i2c1, PIN_SDA, PIN_SCL, 100000, ADDR);
            configure(now);
        }
        return false;
    }
    if (s_step == MEASURING) {
        if (now - s_at >= EVERY_MS) {
            ask(REG_SHUNT, now);
            s_step = SHUNT;
        }
        return false;
    }

    const uint32_t irq = i2c1->hw->raw_intr_stat;
    const bool refused = irq & I2C_IC_RAW_INTR_STAT_TX_ABRT_BITS;
    if (!refused && !(irq & I2C_IC_RAW_INTR_STAT_STOP_DET_BITS) && now - s_at <= STUCK_MS) return false;
    if (refused || !(irq & I2C_IC_RAW_INTR_STAT_STOP_DET_BITS)) {
        const bool had = s->found;
        i2c_deinit(i2c1);
        s_step = LOST;
        s_at = now + RETRY_MS;
        s->found = false;
        return had;
    }

    if (s_step == CONFIGURE) {
        s_step = MEASURING;
        s_at = now;
        return false;
    }
    if (s_step == SHUNT) {
        s_shunt = (int16_t)answer();
        ask(REG_BUS, now);
        s_step = BUS;
        return false;
    }
    s->ma_x10 = s_shunt;
    s->millivolts = (uint16_t)((answer() >> 3) * 4u);
    s->found = true;
    configure(now);
    return true;
}
