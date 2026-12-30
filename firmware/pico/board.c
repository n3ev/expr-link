/*
 * board.c for the Raspberry Pi Pico 2 W (RP2350, Arm cores).
 *
 *   console   USB serial, straight to the PC
 *   link      UART1 on GP4 (TX, pin 6) and GP5 (RX, pin 7), 38400 8N1
 *
 *   A pin 6 (GP4) -> B pin 7 (GP5)
 *   A pin 7 (GP5) <- B pin 6 (GP4)
 *   A pin 8 (GND) -- B pin 8 (GND)
 *
 *   screen    optional, see oled.c
 */
#include "board.h"

#include "hardware/structs/powman.h"
#include "hardware/watchdog.h"
#include "pico/stdio_usb.h"

#include "clock.h"
#include "oled.h"
#include "platform.h"
#include "uart.h"

#define STACK_CANARY 0xC5
#define STACK_MARGIN 128 /* don't paint over the frame we're running in */

extern uint8_t __StackBottom, __StackTop, __data_start__, __bss_end__;

uint8_t g_reset_flags;

enum { RESET_OTHER, RESET_WATCHDOG, RESET_SOFTWARE, RESET_PIN, RESET_BROWN_OUT, RESET_POWER_ON };

static uint8_t reset_cause(void)
{
    const uint32_t r = powman_hw->chip_reset;
    /* "enable" is only true for a watchdog that timed out. Loading new firmware
     * also reboots through the watchdog, and that isn't a fault. */
    if (watchdog_enable_caused_reboot()) return RESET_WATCHDOG;
    if (watchdog_caused_reboot()) return RESET_SOFTWARE;
    if (r & POWMAN_CHIP_RESET_HAD_RUN_LOW_BITS) return RESET_PIN;
    if (r & POWMAN_CHIP_RESET_HAD_BOR_BITS) return RESET_BROWN_OUT;
    if (r & POWMAN_CHIP_RESET_HAD_POR_BITS) return RESET_POWER_ON;
    return RESET_OTHER;
}

static void __attribute__((noinline)) paint_stack(void)
{
    volatile uint8_t *p = &__StackBottom;
    const uint8_t *here = (const uint8_t *)__builtin_frame_address(0) - STACK_MARGIN;
    while (p < here) *p++ = STACK_CANARY;
}

void board_init(void)
{
    g_reset_flags = reset_cause();
    paint_stack();
    clock_init();
    stdio_usb_init();
    uart_init(UART_CONSOLE, CONSOLE_BAUD);
    uart_init(UART_LINK, LINK_BAUD);
    watchdog_enable(1000, true);
}

const char *board_reset_cause(void)
{
    switch (g_reset_flags) {
    case RESET_WATCHDOG:  return "watchdog";
    case RESET_SOFTWARE:  return "software (new firmware)";
    case RESET_PIN:       return "reset pin";
    case RESET_BROWN_OUT: return "brown-out";
    case RESET_POWER_ON:  return "power-on";
    default:              return "unknown";
    }
}

uint16_t board_stack_free(void)
{
    const uint8_t *p = &__StackBottom;
    while (p < &__StackTop && *p == STACK_CANARY) p++;
    return (uint16_t)(p - &__StackBottom);
}

uint16_t board_ram_static(void)
{
    return (uint16_t)(&__bss_end__ - &__data_start__);
}

void platform_kick(void)
{
    watchdog_update();
    uart_flush(UART_CONSOLE);
    oled_poll();
}
