/*
 * proto.h - packet format and frame receiver.
 *
 * On the wire:   0x00 | COBS( header | payload | crc16 ) | 0x00
 *
 *   header[0]  version (high nibble) | packet type (low nibble)
 *   header[1]  sequence number (chosen by the commander, echoed in replies)
 *   header[2]  payload length
 *   payload    0..PKT_MAX_PAYLOAD bytes
 *   crc16      CRC-16/CCITT-FALSE over header+payload, big-endian
 *
 * Why an explicit length when COBS already delimits the frame: if the
 * trailing 0x00 delimiter takes a single bit flip and becomes 0x01, COBS
 * decodes the frame as the original bytes plus one extra 0x00. For a CRC with
 * no final XOR, crc(M | crc_hi) == crc_lo << 8 for every M, so that extended
 * frame passes the CRC check 100% of the time. The length byte catches it
 * (CCSDS space packets carry an explicit length for the same kind of reason).
 *
 * The leading 0x00 terminates any partial garbage the receiver may be holding
 * (e.g. noise picked up while a cable was being plugged in), so the first real
 * frame after a glitch is never lost.
 */
#ifndef PROTO_H
#define PROTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cobs.h"
#include "expr.h"
#include "num.h"

#define PROTO_VERSION 1u

enum {
    PKT_EVAL_REQ = 1, /* commander -> evaluator: payload = ASCII expression */
    PKT_EVAL_RSP = 2, /* evaluator -> commander: payload = eval_rsp_t (8 bytes) */
    PKT_PING = 3,     /* commander -> evaluator: empty payload */
    PKT_PONG = 4,     /* evaluator -> commander: version, max expression length */
};

#define PKT_MAX_PAYLOAD EXPR_MAX_LEN
#define PKT_HEADER_LEN 3u
#define PKT_CRC_LEN 2u
#define PKT_MAX_RAW (PKT_HEADER_LEN + PKT_MAX_PAYLOAD + PKT_CRC_LEN)
#define PKT_MAX_ENCODED COBS_MAX_ENCODED(PKT_MAX_RAW)
#define PKT_MAX_WIRE (PKT_MAX_ENCODED + 2u) /* plus both delimiters */

#define EVAL_RSP_LEN 8u
#define PONG_LEN 2u

typedef struct {
    uint8_t type;
    uint8_t seq;
    uint8_t len;
    uint16_t crc; /* filled in by the receiver; ignored by proto_build */
    uint8_t payload[PKT_MAX_PAYLOAD];
} packet_t;

typedef struct {
    uint8_t status;   /* expr_status_t */
    num_t value;      /* IEEE-754 binary32, little-endian on the wire */
    uint8_t pos;      /* error position */
    uint16_t eval_us; /* evaluation time measured on the evaluator board */
} eval_rsp_t;

typedef enum {
    PROTO_RX_NONE = 0,     /* byte consumed, nothing complete yet */
    PROTO_RX_PACKET,       /* *out holds a valid packet */
    PROTO_RX_ERR_CRC,
    PROTO_RX_ERR_COBS,
    PROTO_RX_ERR_OVERFLOW, /* frame longer than any legal packet */
    PROTO_RX_ERR_RUNT,     /* shorter than header + crc */
    PROTO_RX_ERR_VERSION,
    PROTO_RX_ERR_LENGTH,   /* CRC passed but length byte disagrees with frame */
} proto_rx_status_t;

typedef struct {
    uint32_t packets;
    uint32_t crc_errors;
    uint32_t cobs_errors;
    uint32_t overflows;
    uint32_t runts;
    uint32_t bad_version;
    uint32_t length_errors;
} proto_rx_stats_t;

typedef struct {
    uint8_t buf[PKT_MAX_ENCODED];
    uint8_t len;
    bool discarding;
    proto_rx_stats_t stats;
} proto_rx_t;

/* Serialise a packet into wire bytes. Returns length, 0 on error. */
size_t proto_build(const packet_t *pkt, uint8_t *wire, size_t cap);

void proto_rx_init(proto_rx_t *rx);
proto_rx_status_t proto_rx_feed(proto_rx_t *rx, uint8_t byte, packet_t *out);

void proto_put_eval_rsp(packet_t *pkt, const eval_rsp_t *rsp);
bool proto_get_eval_rsp(const packet_t *pkt, eval_rsp_t *rsp);

#endif
