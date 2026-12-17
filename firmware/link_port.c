#include "link_port.h"

#include "clock.h"
#include "uart.h"

static void port_write(void *ctx, const uint8_t *data, size_t len)
{
    (void)ctx;
    uart_write(UART_LINK, data, len);
}

static int port_read(void *ctx)
{
    (void)ctx;
    return uart_getc(UART_LINK);
}

static uint32_t port_millis(void *ctx)
{
    (void)ctx;
    return clock_millis();
}

static uint16_t port_micros16(void *ctx)
{
    (void)ctx;
    return clock_micros16();
}

const link_io_t g_link_io = {port_write, port_read, port_millis, port_micros16, 0};
