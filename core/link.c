#include "link.h"

#include <string.h>

static void send_packet(const link_io_t *io, const packet_t *pkt)
{
    uint8_t wire[PKT_MAX_WIRE];
    const size_t n = proto_build(pkt, wire, sizeof wire);
    if (n > 0) io->write(io->ctx, wire, n);
}

/* ---------------- commander ---------------- */

void commander_init(commander_t *c, const link_io_t *io, uint8_t first_seq)
{
    memset(c, 0, sizeof *c);
    c->io = io;
    c->next_seq = first_seq;
    proto_rx_init(&c->rx);
}

bool commander_busy(const commander_t *c) { return c->busy; }

static void start_request(commander_t *c)
{
    const uint32_t now = c->io->millis(c->io->ctx);
    c->req.seq = c->next_seq;
    c->busy = true;
    c->attempts = 1;
    c->sent_at = now;
    c->first_sent_at = now;
    c->stats.requests++;
    send_packet(c->io, &c->req);
}

bool commander_send_eval(commander_t *c, const char *expr, size_t len)
{
    if (c->busy || len > PKT_MAX_PAYLOAD) return false;
    c->req.type = PKT_EVAL_REQ;
    c->req.len = (uint8_t)len;
    memcpy(c->req.payload, expr, len);
    start_request(c);
    return true;
}

bool commander_send_ping(commander_t *c)
{
    if (c->busy) return false;
    c->req.type = PKT_PING;
    c->req.len = 0;
    start_request(c);
    return true;
}

static void finish(commander_t *c, link_event_t *ev, link_event_type_t type)
{
    ev->type = type;
    ev->seq = c->req.seq;
    ev->attempts = c->attempts;
    ev->rtt_ms = c->io->millis(c->io->ctx) - c->first_sent_at;
    c->busy = false;
    c->next_seq++;
}

bool commander_poll(commander_t *c, link_event_t *ev)
{
    int b;
    packet_t *pkt = &c->scratch;

    while ((b = c->io->read(c->io->ctx)) >= 0) {
        if (proto_rx_feed(&c->rx, (uint8_t)b, pkt) != PROTO_RX_PACKET) continue;

        if (!c->busy) { c->stats.stale++; continue; }
        if (pkt->seq != c->req.seq) { c->stats.stale++; continue; }

        if (c->req.type == PKT_EVAL_REQ && pkt->type == PKT_EVAL_RSP) {
            if (!proto_get_eval_rsp(pkt, &ev->rsp)) { c->stats.unexpected++; continue; }
            finish(c, ev, LINK_EV_RESULT);
            c->stats.ok++;
            return true;
        }
        if (c->req.type == PKT_PING && pkt->type == PKT_PONG && pkt->len == PONG_LEN) {
            ev->peer_version = pkt->payload[0];
            ev->peer_max_len = pkt->payload[1];
            finish(c, ev, LINK_EV_PONG);
            c->stats.ok++;
            return true;
        }
        c->stats.unexpected++;
    }

    if (c->busy) {
        const uint32_t now = c->io->millis(c->io->ctx);
        if ((uint32_t)(now - c->sent_at) >= LINK_TIMEOUT_MS) {
            if (c->attempts < LINK_MAX_ATTEMPTS) {
                c->attempts++;
                c->stats.retransmits++;
                c->sent_at = now;
                send_packet(c->io, &c->req);
            } else {
                finish(c, ev, LINK_EV_FAILED);
                c->stats.failed++;
                return true;
            }
        }
    }
    return false;
}

/* ---------------- responder ---------------- */

void responder_init(responder_t *r, const link_io_t *io)
{
    memset(r, 0, sizeof *r);
    r->io = io;
    proto_rx_init(&r->rx);
}

static void handle_eval(responder_t *r, responder_event_t *ev)
{
    const packet_t *req = &r->req;
    eval_rsp_t rsp;
    expr_result_t res;
    uint16_t t0 = 0;

    if (r->have_cache && r->cache_seq == req->seq && r->cache_crc == req->crc) {
        r->stats.duplicates++;
        send_packet(r->io, &r->cache_rsp);
        ev->fresh = false;
        (void)proto_get_eval_rsp(&r->cache_rsp, &ev->rsp);
        return;
    }

    if (r->io->micros16) t0 = r->io->micros16(r->io->ctx);
    res = expr_eval((const char *)req->payload, req->len);
    rsp.eval_us = r->io->micros16 ? (uint16_t)(r->io->micros16(r->io->ctx) - t0) : 0;
    rsp.status = (uint8_t)res.status;
    rsp.value = res.value;
    rsp.pos = res.pos;

    r->cache_rsp.type = PKT_EVAL_RSP;
    r->cache_rsp.seq = req->seq;
    proto_put_eval_rsp(&r->cache_rsp, &rsp);
    r->cache_seq = req->seq;
    r->cache_crc = req->crc;
    r->have_cache = true;
    r->stats.evaluated++;

    send_packet(r->io, &r->cache_rsp);
    ev->fresh = true;
    ev->rsp = rsp;
}

bool responder_poll(responder_t *r, responder_event_t *ev)
{
    int b;
    while ((b = r->io->read(r->io->ctx)) >= 0) {
        if (proto_rx_feed(&r->rx, (uint8_t)b, &r->req) != PROTO_RX_PACKET) continue;

        switch (r->req.type) {
        case PKT_EVAL_REQ:
            handle_eval(r, ev);
            ev->req = &r->req;
            return true;
        case PKT_PING: {
            packet_t pong;
            pong.type = PKT_PONG;
            pong.seq = r->req.seq;
            pong.len = PONG_LEN;
            pong.payload[0] = PROTO_VERSION;
            pong.payload[1] = EXPR_MAX_LEN;
            r->stats.pings++;
            send_packet(r->io, &pong);
            break;
        }
        default:
            r->stats.ignored++;
            break;
        }
    }
    return false;
}
