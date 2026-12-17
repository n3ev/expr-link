#include "proto.h"

#include <string.h>

#include "crc16.h"

typedef char num_is_32_bits[(sizeof(num_t) == 4) ? 1 : -1];

size_t proto_build(const packet_t *pkt, uint8_t *wire, size_t cap)
{
    uint8_t raw[PKT_MAX_RAW];
    size_t raw_len, enc_len;
    uint16_t crc;

    if (pkt->len > PKT_MAX_PAYLOAD || pkt->type > 0x0F || cap < 2) return 0;

    raw[0] = (uint8_t)((PROTO_VERSION << 4) | pkt->type);
    raw[1] = pkt->seq;
    raw[2] = pkt->len;
    memcpy(raw + PKT_HEADER_LEN, pkt->payload, pkt->len);
    raw_len = PKT_HEADER_LEN + pkt->len;
    crc = crc16(raw, raw_len);
    raw[raw_len++] = (uint8_t)(crc >> 8);
    raw[raw_len++] = (uint8_t)(crc & 0xFF);

    wire[0] = 0x00;
    enc_len = cobs_encode(raw, raw_len, wire + 1, cap - 2);
    if (enc_len == 0) return 0;
    wire[1 + enc_len] = 0x00;
    return enc_len + 2;
}

void proto_rx_init(proto_rx_t *rx)
{
    memset(rx, 0, sizeof *rx);
}

static proto_rx_status_t finish_frame(proto_rx_t *rx, packet_t *out)
{
    uint8_t raw[PKT_MAX_RAW];
    size_t raw_len;
    uint16_t crc_rx, crc_calc;

    if (!cobs_decode(rx->buf, rx->len, raw, sizeof raw, &raw_len)) {
        rx->stats.cobs_errors++;
        return PROTO_RX_ERR_COBS;
    }
    if (raw_len < PKT_HEADER_LEN + PKT_CRC_LEN) {
        rx->stats.runts++;
        return PROTO_RX_ERR_RUNT;
    }
    crc_rx = (uint16_t)(((uint16_t)raw[raw_len - 2] << 8) | raw[raw_len - 1]);
    crc_calc = crc16(raw, raw_len - PKT_CRC_LEN);
    if (crc_rx != crc_calc) {
        rx->stats.crc_errors++;
        return PROTO_RX_ERR_CRC;
    }
    if ((raw[0] >> 4) != PROTO_VERSION) {
        rx->stats.bad_version++;
        return PROTO_RX_ERR_VERSION;
    }
    if ((size_t)raw[2] + PKT_HEADER_LEN + PKT_CRC_LEN != raw_len) {
        rx->stats.length_errors++;
        return PROTO_RX_ERR_LENGTH;
    }
    out->type = raw[0] & 0x0F;
    out->seq = raw[1];
    out->len = (uint8_t)(raw_len - PKT_HEADER_LEN - PKT_CRC_LEN);
    out->crc = crc_rx;
    memcpy(out->payload, raw + PKT_HEADER_LEN, out->len);
    rx->stats.packets++;
    return PROTO_RX_PACKET;
}

proto_rx_status_t proto_rx_feed(proto_rx_t *rx, uint8_t byte, packet_t *out)
{
    if (byte == 0x00) {
        proto_rx_status_t st = PROTO_RX_NONE;
        if (rx->discarding) {
            st = PROTO_RX_ERR_OVERFLOW; /* counted when it started */
        } else if (rx->len > 0) {
            st = finish_frame(rx, out);
        } /* else: empty frame (back-to-back delimiters) - normal, ignore */
        rx->len = 0;
        rx->discarding = false;
        return st;
    }
    if (rx->discarding) return PROTO_RX_NONE;
    if (rx->len >= sizeof rx->buf) {
        rx->discarding = true;
        rx->stats.overflows++;
        return PROTO_RX_NONE;
    }
    rx->buf[rx->len++] = byte;
    return PROTO_RX_NONE;
}

static void put_u32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t get_u32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

void proto_put_eval_rsp(packet_t *pkt, const eval_rsp_t *rsp)
{
    uint32_t bits;
    memcpy(&bits, &rsp->value, sizeof bits);
    pkt->payload[0] = rsp->status;
    put_u32le(pkt->payload + 1, bits);
    pkt->payload[5] = rsp->pos;
    pkt->payload[6] = (uint8_t)(rsp->eval_us & 0xFF);
    pkt->payload[7] = (uint8_t)(rsp->eval_us >> 8);
    pkt->len = EVAL_RSP_LEN;
}

bool proto_get_eval_rsp(const packet_t *pkt, eval_rsp_t *rsp)
{
    uint32_t bits;
    if (pkt->type != PKT_EVAL_RSP || pkt->len != EVAL_RSP_LEN) return false;
    if (pkt->payload[0] >= EXPR_STATUS_COUNT) return false;
    rsp->status = pkt->payload[0];
    bits = get_u32le(pkt->payload + 1);
    memcpy(&rsp->value, &bits, sizeof bits);
    rsp->pos = pkt->payload[5];
    rsp->eval_us = (uint16_t)(pkt->payload[6] | ((uint16_t)pkt->payload[7] << 8));
    if (rsp->status == EXPR_OK && !NUM_ISFINITE(rsp->value)) return false;
    return true;
}
