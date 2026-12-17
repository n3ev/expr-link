/*
 * cobs.h - Consistent Overhead Byte Stuffing.
 *
 * Removes every 0x00 from a buffer so 0x00 can be used as an unambiguous frame
 * delimiter on the wire. Overhead is 1 byte per 254 bytes of payload (+1).
 * A receiver that loses sync recovers at the very next 0x00.
 */
#ifndef COBS_H
#define COBS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Worst-case encoded size for n input bytes (excluding the delimiter). */
#define COBS_MAX_ENCODED(n) ((n) + ((n) / 254u) + 1u)

/* Returns the encoded length, or 0 if dst_cap is too small. */
size_t cobs_encode(const uint8_t *src, size_t len, uint8_t *dst, size_t dst_cap);

/* Decodes `len` bytes (no delimiter). Returns false on malformed input or if
 * dst_cap is too small. */
bool cobs_decode(const uint8_t *src, size_t len, uint8_t *dst, size_t dst_cap,
                 size_t *out_len);

#endif
