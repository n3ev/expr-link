#include "board.h"

#include <avr/interrupt.h>
#include <avr/io.h>
#include <avr/wdt.h>

#include "clock.h"
#include "uart.h"

#define STACK_CANARY 0xC5

/* Reset flags survive here; .noinit is not zeroed by the C runtime. */
uint8_t g_reset_flags __attribute__((section(".noinit")));

/* .init1 runs before the stack pointer is even set up: fill all free RAM
 * between the end of .bss and the top of RAM with a canary byte so we can
 * later measure how deep the stack has ever grown. */
void board_paint_stack(void) __attribute__((naked, used, section(".init1")));
void board_paint_stack(void)
{
    __asm volatile(
        "    ldi r30, lo8(_end)\n"
        "    ldi r31, hi8(_end)\n"
        "    ldi r24, %0\n"
        "    ldi r25, hi8(__stack)\n"
        "    rjmp 2f\n"
        "1:  st Z+, r24\n"
        "2:  cpi r30, lo8(__stack)\n"
        "    cpc r31, r25\n"
        "    brlo 1b\n"
        "    breq 1b\n" ::"i"(STACK_CANARY));
}

/* .init3: after the stack exists, before main. Grab and clear the reset
 * flags and stop the watchdog: after a watchdog reset it stays armed with the
 * shortest timeout and would reset us again before main could reconfigure it. */
void board_early_init(void) __attribute__((naked, used, section(".init3")));
void board_early_init(void)
{
    g_reset_flags = MCUSR;
    MCUSR = 0;
    wdt_disable();
}

void board_init(void)
{
    clock_init();
    uart_init(UART_CONSOLE, CONSOLE_BAUD);
    uart_init(UART_LINK, LINK_BAUD);
    sei();
    /* Main loops run in well under a millisecond; 1 s means "really stuck". */
    wdt_enable(WDTO_1S);
}

const char *board_reset_cause(void)
{
    if (g_reset_flags & (1 << WDRF)) return "watchdog";
    if (g_reset_flags & (1 << BORF)) return "brown-out";
    if (g_reset_flags & (1 << EXTRF)) return "reset pin";
    if (g_reset_flags & (1 << PORF)) return "power-on";
    if (g_reset_flags & (1 << JTRF)) return "JTAG";
    return "unknown (flags cleared by bootloader?)";
}

extern uint8_t _end;
extern uint8_t __stack;
extern uint8_t __data_start;

uint16_t board_stack_free(void)
{
    const uint8_t *p = &_end;
    uint16_t n = 0;
    while (p <= &__stack && *p == STACK_CANARY) {
        p++;
        n++;
    }
    return n;
}

uint16_t board_ram_static(void)
{
    return (uint16_t)(&_end - &__data_start);
}
