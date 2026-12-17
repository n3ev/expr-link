#include "crc16.h"

/* Bitwise implementation: 8 shifts per byte. A 512-byte lookup table would be
 * ~8x faster, but frames are at most ~124 bytes and the link runs at 38400
 * baud, so the CPU time is negligible next to the wire time and the flash is
 * better kept. */
uint16_t crc16_update(uint16_t crc, const uint8_t *data, size_t len)
{
    size_t i;
    uint8_t b;
    for (i = 0; i < len; i++) {
        crc ^= (uint16_t)((uint16_t)data[i] << 8);
        for (b = 0; b < 8; b++) {
            if (crc & 0x8000u)
                crc = (uint16_t)((crc << 1) ^ 0x1021u);
            else
                crc = (uint16_t)(crc << 1);
        }
    }
    return crc;
}
