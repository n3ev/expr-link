#include "cobs.h"

size_t cobs_encode(const uint8_t *src, size_t len, uint8_t *dst, size_t dst_cap)
{
    size_t r = 0, w = 1, code_idx = 0;
    uint8_t code = 1;

    if (dst_cap < COBS_MAX_ENCODED(len)) return 0;

    while (r < len) {
        if (src[r] == 0) {
            dst[code_idx] = code;
            code = 1;
            code_idx = w++;
            r++;
        } else {
            dst[w++] = src[r++];
            code++;
            if (code == 0xFF) {
                dst[code_idx] = code;
                code = 1;
                code_idx = w++;
            }
        }
    }
    dst[code_idx] = code;
    return w;
}

bool cobs_decode(const uint8_t *src, size_t len, uint8_t *dst, size_t dst_cap,
                 size_t *out_len)
{
    size_t r = 0, w = 0;

    while (r < len) {
        const uint8_t code = src[r++];
        uint8_t i;
        if (code == 0) return false;
        for (i = 1; i < code; i++) {
            if (r >= len || src[r] == 0 || w >= dst_cap) return false;
            dst[w++] = src[r++];
        }
        /* A group shorter than 0xFF implies a zero, except at the very end. */
        if (code != 0xFF && r < len) {
            if (w >= dst_cap) return false;
            dst[w++] = 0;
        }
    }
    *out_len = w;
    return true;
}
