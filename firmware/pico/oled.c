/*
 * oled.c - SSD1306 on I2C0, 400 kHz.
 *
 *   SDA  pin 26 (GP20)      GND  pin 28
 *   SCL  pin 27 (GP21)      VCC  pin 36 (3V3)
 *
 * oled_poll() tops up the I2C chip's 16-byte queue and returns straight away.
 * Only the 8-pixel rows that changed are sent. If the screen stops answering,
 * or was never there, it is looked for again once a second. Everything is sent
 * afresh every two seconds, in case the screen lost power in between.
 */
#include "oled.h"

#include <stdbool.h>
#include <string.h>

#include "hardware/gpio.h"
#include "hardware/i2c.h"

#include "clock.h"
#include "screen.h"

#define PIN_SDA 20
#define PIN_SCL 21
#define RETRY_MS 1000u
#define STUCK_MS 100u
#define REFRESH_MS 2000u

#define CONTROL_COMMANDS 0x00
#define CONTROL_PIXELS 0x40

static const uint8_t setup[] = {
    CONTROL_COMMANDS,
    0xD5, 0xF0, /* fastest refresh, so a camera sees less flicker */
    0xA8, 0x3F, /* 64 rows */
    0xD3, 0x00, 0x40, /* no offset */
    0x8D, 0x14, /* make its own high voltage from 3.3 V */
    0x20, 0x02, /* write one 8-pixel row at a time */
    0xA1, 0xC8, /* the right way up with the pins on top */
    0xDA, 0x12, 0x81, 0xCF, 0xD9, 0xF1, 0xDB, 0x40, /* panel type, brightness */
    0xA4, 0xA6, 0x2E, /* show memory, not inverted, no scrolling */
};
static const uint8_t turn_on[] = {CONTROL_COMMANDS, 0xAF}; /* after the first picture is in */

static enum { LOST, SETUP, IDLE, ADDRESS, PIXELS, TURN_ON } s_step = LOST;
static uint8_t s_tx[1 + SCREEN_W];
static uint8_t s_len, s_pos, s_page;
static uint8_t s_addr = 0x3C;                    /* some are at 0x3D */
static bool s_found, s_lit;
static uint8_t s_stale = 0xFF;                   /* one bit per row the screen doesn't have yet */
static uint8_t s_shown[SCREEN_PAGES][SCREEN_W];
static uint32_t s_retry_at, s_moved_at, s_setup_at;

const char *screen_status(void) { return s_found ? "connected" : "not found"; }

static void feed(uint32_t now)
{
    i2c_hw_t *hw = i2c0->hw;
    while (s_pos < s_len && (hw->status & I2C_IC_STATUS_TFNF_BITS)) {
        const bool last = s_pos + 1 == s_len;
        hw->data_cmd = s_tx[s_pos++] | (last ? I2C_IC_DATA_CMD_STOP_BITS : 0u);
        s_moved_at = now;
    }
}

static void send(const uint8_t *data, size_t len, uint32_t now)
{
    memcpy(s_tx, data, len);
    s_len = (uint8_t)len;
    s_pos = 0;
    s_moved_at = now;
    (void)i2c0->hw->clr_stop_det;
    feed(now);
}

static void lost(uint32_t now)
{
    i2c_deinit(i2c0);
    if (!s_found) s_addr ^= 0x3C ^ 0x3D; /* try the other address next time */
    s_step = LOST;
    s_found = s_lit = false;
    s_retry_at = now + RETRY_MS;
}

/* A reset in the middle of a byte can leave the screen holding SDA low. Nine
 * clocks make it let go. */
static void free_bus(void)
{
    gpio_init(PIN_SDA);
    gpio_init(PIN_SCL);
    gpio_pull_up(PIN_SDA);
    gpio_pull_up(PIN_SCL);
    for (int i = 0; i < 9; i++) {
        gpio_set_dir(PIN_SCL, GPIO_OUT); /* output value is 0 after gpio_init */
        busy_wait_us_32(3);
        gpio_set_dir(PIN_SCL, GPIO_IN);
        busy_wait_us_32(3);
    }
}

static void set_up(uint32_t now)
{
    s_step = SETUP;
    s_setup_at = now;
    send(setup, sizeof setup, now);
}

static void start(uint32_t now)
{
    free_bus();
    i2c_init(i2c0, 400000);
    gpio_set_function(PIN_SDA, GPIO_FUNC_I2C);
    gpio_set_function(PIN_SCL, GPIO_FUNC_I2C);
    i2c0->hw->enable = 0;
    i2c0->hw->tar = s_addr;
    i2c0->hw->enable = 1;
    set_up(now);
}

/* The last transfer is done: pick the next one. */
static void next(uint32_t now)
{
    if (s_step == SETUP) {
        s_found = true;
        s_lit = false;
        s_stale = 0xFF;
    } else if (s_step == ADDRESS) {
        uint8_t row[1 + SCREEN_W];
        row[0] = CONTROL_PIXELS;
        memcpy(row + 1, g_screen[s_page], SCREEN_W);
        memcpy(s_shown[s_page], g_screen[s_page], SCREEN_W);
        s_stale &= (uint8_t)~(1u << s_page);
        s_step = PIXELS;
        send(row, sizeof row, now);
        return;
    } else if (s_step == TURN_ON) {
        s_lit = true;
    }

    s_step = IDLE;
    for (uint8_t p = 0; p < SCREEN_PAGES; p++) {
        if ((s_stale >> p & 1) || memcmp(s_shown[p], g_screen[p], SCREEN_W) != 0) {
            const uint8_t go[] = {CONTROL_COMMANDS, (uint8_t)(0xB0 | p), 0x00, 0x10};
            s_page = p;
            s_step = ADDRESS;
            send(go, sizeof go, now);
            return;
        }
    }
    if (!s_lit) {
        s_step = TURN_ON;
        send(turn_on, sizeof turn_on, now);
    } else if (now - s_setup_at >= REFRESH_MS) {
        set_up(now);
    }
}

void oled_poll(void)
{
    const uint32_t now = clock_millis();
    if (s_step == LOST) {
        if ((int32_t)(now - s_retry_at) >= 0) start(now);
        return;
    }
    if (s_step == IDLE) {
        next(now);
        return;
    }
    const uint32_t irq = i2c0->hw->raw_intr_stat;
    if (irq & I2C_IC_RAW_INTR_STAT_TX_ABRT_BITS) { /* nobody answered */
        lost(now);
        return;
    }
    feed(now);
    if (s_pos == s_len && (irq & I2C_IC_RAW_INTR_STAT_STOP_DET_BITS)) {
        next(now);
    } else if (now - s_moved_at > STUCK_MS) {
        lost(now);
    }
}
