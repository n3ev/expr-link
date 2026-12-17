/*
 * link.h - request/response reliability layer (stop-and-wait ARQ).
 *
 * Commander (board A): sends one request at a time, retransmits the identical
 * frame if no matching reply arrives within LINK_TIMEOUT_MS, and gives up
 * after LINK_MAX_ATTEMPTS transmissions.
 *
 * Responder (board B): evaluates each new request once and caches the reply.
 * A retransmitted request (same sequence number AND same CRC) is answered from
 * the cache instead of being evaluated again, so a lost reply never causes
 * duplicated work. Keying on the CRC as well as the sequence number means a
 * commander that reboots and restarts at seq 0 cannot be handed a stale answer
 * to a different expression.
 *
 * Both state machines are platform-independent; all I/O goes through
 * link_io_t so they run unchanged on the AVR and in the host test harness.
 */
#ifndef LINK_H
#define LINK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "proto.h"

#define LINK_TIMEOUT_MS 250u
#define LINK_MAX_ATTEMPTS 4u

typedef struct {
    void (*write)(void *ctx, const uint8_t *data, size_t len);
    int (*read)(void *ctx);           /* next received byte, or -1 if none */
    uint32_t (*millis)(void *ctx);    /* monotonic ms */
    uint16_t (*micros16)(void *ctx);  /* free-running us counter, may be NULL */
    void *ctx;
} link_io_t;

/* ---------------- commander ---------------- */

typedef enum {
    LINK_EV_RESULT = 1, /* evaluator replied to an EVAL_REQ */
    LINK_EV_PONG,       /* evaluator replied to a PING */
    LINK_EV_FAILED,     /* no valid reply after LINK_MAX_ATTEMPTS sends */
} link_event_type_t;

typedef struct {
    link_event_type_t type;
    uint8_t seq;
    uint8_t attempts;   /* transmissions used, 1 == no retries */
    uint32_t rtt_ms;    /* first transmission -> reply */
    eval_rsp_t rsp;     /* LINK_EV_RESULT */
    uint8_t peer_version, peer_max_len; /* LINK_EV_PONG */
} link_event_t;

typedef struct {
    uint32_t requests;
    uint32_t ok;
    uint32_t failed;
    uint32_t retransmits;
    uint32_t stale;      /* valid reply for an old sequence number */
    uint32_t unexpected; /* valid frame that made no sense right now */
} commander_stats_t;

typedef struct {
    const link_io_t *io;
    proto_rx_t rx;
    packet_t req;
    packet_t scratch;
    bool busy;
    uint8_t next_seq;
    uint8_t attempts;
    uint32_t sent_at;
    uint32_t first_sent_at;
    commander_stats_t stats;
} commander_t;

void commander_init(commander_t *c, const link_io_t *io, uint8_t first_seq);
bool commander_busy(const commander_t *c);
/* Return false if busy or the expression is too long. */
bool commander_send_eval(commander_t *c, const char *expr, size_t len);
bool commander_send_ping(commander_t *c);
/* Drive the state machine. Returns true and fills *ev when a request completes. */
bool commander_poll(commander_t *c, link_event_t *ev);

/* ---------------- responder ---------------- */

typedef struct {
    uint32_t evaluated;
    uint32_t duplicates;
    uint32_t pings;
    uint32_t ignored;
} responder_stats_t;

typedef struct {
    bool fresh;            /* false when served from the duplicate cache */
    const packet_t *req;   /* the request; valid until the next poll */
    eval_rsp_t rsp;
} responder_event_t;

typedef struct {
    const link_io_t *io;
    proto_rx_t rx;
    packet_t req;
    bool have_cache;
    uint8_t cache_seq;
    uint16_t cache_crc;
    packet_t cache_rsp;
    responder_stats_t stats;
} responder_t;

void responder_init(responder_t *r, const link_io_t *io);
/* Process received bytes. Returns true and fills *ev when an EVAL_REQ was
 * answered (fresh or from cache). */
bool responder_poll(responder_t *r, responder_event_t *ev);

#endif
