/*
 * test_proto.c - CRC, COBS and frame receiver tests.
 */
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "cobs.h"
#include "crc16.h"
#include "proto.h"

static uint32_t g_rng = 12345u;
static uint32_t rnd(void)
{
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 17;
    g_rng ^= g_rng << 5;
    return g_rng;
}

static void test_crc(void)
{
    const uint8_t msg[] = "123456789";
    CHECK(crc16(msg, 9) == 0x29B1, "CRC-16/CCITT-FALSE check value: got 0x%04X", crc16(msg, 9));
    CHECK(crc16(msg, 0) == 0xFFFF, "empty input returns init");
    /* incremental == one-shot */
    CHECK(crc16_update(crc16(msg, 4), msg + 4, 5) == 0x29B1, "incremental CRC");
}

/* Exhaustive bit-error analysis for a maximum-size packet (125 bytes =
 * 1000 bits including the CRC field).
 *
 * A CRC is affine: crc(M ^ E) = crc(M) ^ crc_init0(E). So an error pattern is
 * undetected exactly when the XOR of its bits' "syndromes" is zero, where the
 * syndrome of a data bit is crc_init0 of that single bit, and the syndrome of
 * a CRC-field bit is the bit itself. With 1000 syndromes we can check every
 * 1-, 2- and 3-bit error (1.7e8 patterns) and count every undetectable 4-bit
 * error (4.1e10 patterns) in well under a second.
 *
 * Note what this does NOT cover: errors that change the frame length. That
 * is the gap the length byte closes (see test_rx_errors). */
static void test_crc_hamming_distance(void)
{
    enum { DATA = PKT_MAX_RAW - 2, BITS = PKT_MAX_RAW * 8 };
    static uint16_t syn[BITS];
    static int16_t pos_of[65536];
    static uint32_t pair_count[65536];
    uint8_t buf[DATA];
    size_t i, j;
    unsigned long zero1 = 0, dup2 = 0, und3 = 0;
    double und4 = 0;

    for (i = 0; i < DATA * 8; i++) {
        memset(buf, 0, sizeof buf);
        buf[i / 8] = (uint8_t)(0x80u >> (i % 8));
        syn[i] = crc16_update(0, buf, DATA);
    }
    for (i = 0; i < 16; i++) syn[DATA * 8 + i] = (uint16_t)(0x8000u >> i);

    for (i = 0; i < 65536; i++) pos_of[i] = -1;
    for (i = 0; i < BITS; i++) {
        if (syn[i] == 0) zero1++;
        if (pos_of[syn[i]] >= 0) dup2++;
        pos_of[syn[i]] = (int16_t)i;
    }
    memset(pair_count, 0, sizeof pair_count);
    for (i = 0; i < BITS; i++) {
        for (j = i + 1; j < BITS; j++) {
            const uint16_t x = (uint16_t)(syn[i] ^ syn[j]);
            const int16_t k = pos_of[x];
            if (k > (int16_t)j) und3++;
            pair_count[x]++;
        }
    }
    for (i = 0; i < 65536; i++) und4 += (double)pair_count[i] * (pair_count[i] - 1) / 2.0;

    printf("  CRC-16 on a %d-bit frame: undetected 1-bit %lu, 2-bit %lu, 3-bit %lu; "
           "4-bit %.0f of 4.14e10 (%.2e)\n",
           BITS, zero1, dup2, und3, und4, und4 / 4.1417124750e10);
    CHECK(zero1 == 0 && dup2 == 0 && und3 == 0,
          "every 1-, 2- and 3-bit error must be detected (Hamming distance >= 4)");
    CHECK(und4 > 0, "4-bit escapes expected to exist (HD is exactly 4)");
}

static void cobs_vec(const uint8_t *in, size_t n, const uint8_t *want, size_t wn)
{
    uint8_t enc[600], dec[600];
    size_t en, dn = 0;
    en = cobs_encode(in, n, enc, sizeof enc);
    CHECK(en == wn && memcmp(enc, want, wn) == 0, "COBS encode of %zu bytes: got %zu bytes", n, en);
    CHECK(memchr(enc, 0, en) == NULL, "COBS output contains no zero");
    CHECK(cobs_decode(enc, en, dec, sizeof dec, &dn) && dn == n && memcmp(dec, in, n) == 0,
          "COBS decode of %zu bytes", n);
}

static void test_cobs_vectors(void)
{
    /* reference vectors from the COBS paper / Wikipedia */
    { const uint8_t i[] = {0x00}, o[] = {0x01, 0x01}; cobs_vec(i, sizeof i, o, sizeof o); }
    { const uint8_t i[] = {0x00, 0x00}, o[] = {0x01, 0x01, 0x01}; cobs_vec(i, sizeof i, o, sizeof o); }
    { const uint8_t i[] = {0x00, 0x11, 0x00}, o[] = {0x01, 0x02, 0x11, 0x01}; cobs_vec(i, sizeof i, o, sizeof o); }
    { const uint8_t i[] = {0x11, 0x22, 0x00, 0x33}, o[] = {0x03, 0x11, 0x22, 0x02, 0x33}; cobs_vec(i, sizeof i, o, sizeof o); }
    { const uint8_t i[] = {0x11, 0x22, 0x33, 0x44}, o[] = {0x05, 0x11, 0x22, 0x33, 0x44}; cobs_vec(i, sizeof i, o, sizeof o); }
    { const uint8_t i[] = {0x11, 0x00, 0x00, 0x00}, o[] = {0x02, 0x11, 0x01, 0x01, 0x01}; cobs_vec(i, sizeof i, o, sizeof o); }
    { const uint8_t i[1] = {0}, o[] = {0x01}; cobs_vec(i, 0, o, sizeof o); } /* empty input */
    {   /* 254 non-zero bytes: one full block */
        uint8_t i[254], o[256];
        size_t k;
        for (k = 0; k < 254; k++) i[k] = (uint8_t)(k + 1);
        o[0] = 0xFF;
        memcpy(o + 1, i, 254);
        o[255] = 0x01;
        cobs_vec(i, 254, o, 256);
    }
    {   /* 255 bytes 0x00..0xFE */
        uint8_t i[255], o[257];
        size_t k;
        for (k = 0; k < 255; k++) i[k] = (uint8_t)k;
        o[0] = 0x01;
        o[1] = 0xFF;
        for (k = 1; k < 255; k++) o[k + 1] = (uint8_t)k;
        o[256] = 0x01;
        cobs_vec(i, 255, o, 257);
    }
}

static void test_cobs_random(void)
{
    uint8_t in[400], enc[420], dec[400];
    int iter;
    for (iter = 0; iter < 20000; iter++) {
        const size_t n = rnd() % sizeof in;
        size_t k, en, dn = 0;
        const unsigned zero_pct = rnd() % 100;
        for (k = 0; k < n; k++) in[k] = (rnd() % 100 < zero_pct) ? 0 : (uint8_t)(rnd() | 1);
        en = cobs_encode(in, n, enc, sizeof enc);
        CHECK(en > 0 && en <= COBS_MAX_ENCODED(n), "encoded size %zu for %zu", en, n);
        CHECK(memchr(enc, 0, en) == NULL, "no zeros in output");
        CHECK(cobs_decode(enc, en, dec, sizeof dec, &dn) && dn == n && memcmp(in, dec, n) == 0,
              "round trip n=%zu", n);
        if (g_failures) return;
    }
}

static void test_cobs_rejects(void)
{
    uint8_t dec[8];
    size_t dn;
    { const uint8_t bad[] = {0x05, 0x11, 0x22}; CHECK(!cobs_decode(bad, 3, dec, 8, &dn), "truncated block"); }
    { const uint8_t bad[] = {0x03, 0x11, 0x00}; CHECK(!cobs_decode(bad, 3, dec, 8, &dn), "zero inside block"); }
    { const uint8_t bad[] = {0x00}; CHECK(!cobs_decode(bad, 1, dec, 8, &dn), "zero code byte"); }
    { const uint8_t big[] = {0x09, 1, 2, 3, 4, 5, 6, 7, 8}; CHECK(!cobs_decode(big, 9, dec, 4, &dn), "dst too small"); }
    { uint8_t out[2]; const uint8_t in[4] = {1, 2, 3, 4}; CHECK(cobs_encode(in, 4, out, 2) == 0, "encode dst too small"); }
}

/* Feed bytes into a receiver; return the last status that was not NONE. */
static proto_rx_status_t feed(proto_rx_t *rx, const uint8_t *b, size_t n, packet_t *out, int *packets)
{
    proto_rx_status_t last = PROTO_RX_NONE;
    size_t i;
    for (i = 0; i < n; i++) {
        const proto_rx_status_t st = proto_rx_feed(rx, b[i], out);
        if (st != PROTO_RX_NONE) last = st;
        if (st == PROTO_RX_PACKET && packets) (*packets)++;
    }
    return last;
}

static void test_packet_roundtrip(void)
{
    packet_t p, q;
    proto_rx_t rx;
    uint8_t wire[PKT_MAX_WIRE];
    size_t n, len;
    int got;

    proto_rx_init(&rx);
    for (len = 0; len <= PKT_MAX_PAYLOAD; len++) {
        size_t k;
        p.type = PKT_EVAL_REQ;
        p.seq = (uint8_t)len;
        p.len = (uint8_t)len;
        for (k = 0; k < len; k++) p.payload[k] = (uint8_t)rnd(); /* includes zeros */
        n = proto_build(&p, wire, sizeof wire);
        CHECK(n > 0 && n <= PKT_MAX_WIRE, "build len %zu -> %zu", len, n);
        CHECK(wire[0] == 0 && wire[n - 1] == 0 && memchr(wire + 1, 0, n - 2) == NULL,
              "delimiters only at the ends");
        got = 0;
        feed(&rx, wire, n, &q, &got);
        CHECK(got == 1 && q.type == p.type && q.seq == p.seq && q.len == p.len &&
                  memcmp(q.payload, p.payload, len) == 0,
              "packet round trip len %zu", len);
    }
    CHECK(rx.stats.packets == PKT_MAX_PAYLOAD + 1 && rx.stats.crc_errors == 0, "stats clean");

    p.len = PKT_MAX_PAYLOAD + 1;
    CHECK(proto_build(&p, wire, sizeof wire) == 0, "oversize payload rejected");
    p.len = 1;
    p.type = 0x10;
    CHECK(proto_build(&p, wire, sizeof wire) == 0, "type > 4 bits rejected");
    p.type = PKT_PING;
    CHECK(proto_build(&p, wire, 4) == 0, "small wire buffer rejected");
}

static void test_eval_rsp_codec(void)
{
    packet_t p;
    eval_rsp_t a, b;
    a.status = EXPR_OK;
    a.value = -6.0f;
    a.pos = 0;
    a.eval_us = 1234;
    p.type = PKT_EVAL_RSP;
    proto_put_eval_rsp(&p, &a);
    CHECK(p.len == EVAL_RSP_LEN, "rsp length");
    /* -6.0f = 0xC0C00000, little-endian on the wire */
    CHECK(p.payload[1] == 0x00 && p.payload[2] == 0x00 && p.payload[3] == 0xC0 && p.payload[4] == 0xC0,
          "float byte order");
    CHECK(proto_get_eval_rsp(&p, &b) && b.status == a.status && b.value == a.value &&
              b.eval_us == 1234,
          "rsp decode");
    p.payload[0] = EXPR_STATUS_COUNT;
    CHECK(!proto_get_eval_rsp(&p, &b), "unknown status rejected");
    p.payload[0] = EXPR_OK;
    p.payload[1] = 0; p.payload[2] = 0; p.payload[3] = 0x80; p.payload[4] = 0x7F; /* +inf */
    CHECK(!proto_get_eval_rsp(&p, &b), "OK with inf value rejected");
    p.len = 7;
    CHECK(!proto_get_eval_rsp(&p, &b), "short rsp rejected");
}

static void test_rx_errors(void)
{
    packet_t p, q;
    proto_rx_t rx;
    uint8_t wire[PKT_MAX_WIRE], junk[300];
    size_t n, k;
    int got;

    p.type = PKT_EVAL_REQ;
    p.seq = 7;
    memcpy(p.payload, "-sqrt(2+4.25*8)", 15);
    p.len = 15;
    n = proto_build(&p, wire, sizeof wire);

    /* garbage before a frame: the leading delimiter flushes it */
    proto_rx_init(&rx);
    for (k = 0; k < 40; k++) junk[k] = (uint8_t)(rnd() | 1);
    feed(&rx, junk, 40, &q, NULL);
    got = 0;
    feed(&rx, wire, n, &q, &got);
    CHECK(got == 1 && q.seq == 7, "frame after garbage is received");

    /* single corrupted byte -> CRC or COBS error, never a packet */
    for (k = 1; k < n - 1; k++) {
        uint8_t w2[PKT_MAX_WIRE];
        proto_rx_status_t st;
        memcpy(w2, wire, n);
        w2[k] ^= 0x10;
        if (w2[k] == 0) w2[k] = 0x01; /* a byte turned into 0x00 is the split-frame case below */
        proto_rx_init(&rx);
        got = 0;
        st = feed(&rx, w2, n, &q, &got);
        CHECK(got == 0 && (st == PROTO_RX_ERR_CRC || st == PROTO_RX_ERR_COBS),
              "corrupt byte %zu: status %d", k, st);
    }

    /* a byte that becomes 0x00 splits the frame: both halves are rejected */
    {
        uint8_t w2[PKT_MAX_WIRE];
        memcpy(w2, wire, n);
        w2[n / 2] = 0x00;
        proto_rx_init(&rx);
        got = 0;
        feed(&rx, w2, n, &q, &got);
        CHECK(got == 0 && rx.stats.packets == 0, "split frame rejected");
    }

    /* dropped byte */
    proto_rx_init(&rx);
    got = 0;
    feed(&rx, wire, n / 2, &q, &got);
    feed(&rx, wire + n / 2 + 1, n - n / 2 - 1, &q, &got);
    CHECK(got == 0, "frame with dropped byte rejected");

    /* runaway frame (no delimiter) is discarded, receiver recovers */
    proto_rx_init(&rx);
    for (k = 0; k < sizeof junk; k++) junk[k] = (uint8_t)(rnd() | 1);
    feed(&rx, junk, sizeof junk, &q, NULL);
    CHECK(rx.stats.overflows == 1, "overflow counted once, got %u", (unsigned)rx.stats.overflows);
    got = 0;
    CHECK(feed(&rx, wire, n, &q, &got) == PROTO_RX_PACKET && got == 1, "recovers after overflow");

    /* runt frame */
    {
        const uint8_t runt[] = {0x00, 0x02, 0x11, 0x00};
        proto_rx_init(&rx);
        CHECK(feed(&rx, runt, sizeof runt, &q, NULL) == PROTO_RX_ERR_RUNT, "runt rejected");
    }

    /* wrong protocol version with a valid CRC */
    {
        uint8_t raw[5] = {0x21, 0x05, 0x00, 0, 0}, enc[8], w2[10];
        const uint16_t crc = crc16(raw, 3);
        size_t en;
        raw[3] = (uint8_t)(crc >> 8);
        raw[4] = (uint8_t)crc;
        en = cobs_encode(raw, 5, enc, sizeof enc);
        w2[0] = 0;
        memcpy(w2 + 1, enc, en);
        w2[en + 1] = 0;
        proto_rx_init(&rx);
        CHECK(feed(&rx, w2, en + 2, &q, NULL) == PROTO_RX_ERR_VERSION, "bad version rejected");
    }

    /* length byte that disagrees with the frame, valid CRC */
    {
        uint8_t raw[6] = {0x11, 0x05, 0x02, '7', 0, 0}, enc[10], w2[12];
        const uint16_t crc = crc16(raw, 4);
        size_t en;
        raw[4] = (uint8_t)(crc >> 8);
        raw[5] = (uint8_t)crc;
        en = cobs_encode(raw, 6, enc, sizeof enc);
        w2[0] = 0;
        memcpy(w2 + 1, enc, en);
        w2[en + 1] = 0;
        proto_rx_init(&rx);
        CHECK(feed(&rx, w2, en + 2, &q, NULL) == PROTO_RX_ERR_LENGTH, "length mismatch rejected");
    }

    /* Regression: a single bit flip turning the trailing delimiter 0x00 into
     * 0x01 makes COBS decode the packet plus one extra 0x00, and that
     * extended frame always satisfies the CRC. The length byte must reject it. */
    {
        uint8_t w2[PKT_MAX_WIRE + 2];
        size_t m = n;
        memcpy(w2, wire, n);
        w2[m - 1] = 0x01;  /* corrupted trailing delimiter */
        w2[m++] = 0x00;    /* next frame's leading delimiter ends it */
        proto_rx_init(&rx);
        got = 0;
        CHECK(feed(&rx, w2, m, &q, &got) == PROTO_RX_ERR_LENGTH && got == 0,
              "trailing delimiter 0x00->0x01 must not yield a packet");
        CHECK(rx.stats.length_errors == 1, "counted as a length error");
    }
    /* ...and the CRC property itself, so nobody 'simplifies' the length away */
    {
        uint8_t m2[64];
        size_t it, len2, hits = 0;
        for (it = 0; it < 1000; it++) {
            uint16_t c;
            size_t j;
            len2 = 3 + rnd() % 50;
            for (j = 0; j < len2; j++) m2[j] = (uint8_t)rnd();
            c = crc16(m2, len2);
            m2[len2] = (uint8_t)(c >> 8);
            if (crc16(m2, len2 + 1) == (uint16_t)((c & 0xFF) << 8)) hits++;
        }
        CHECK(hits == 1000, "CRC trailing-zero property holds (%zu/1000)", hits);
    }

    /* back-to-back delimiters are silent */
    {
        const uint8_t zeros[16] = {0};
        proto_rx_init(&rx);
        CHECK(feed(&rx, zeros, sizeof zeros, &q, NULL) == PROTO_RX_NONE, "idle zeros ignored");
    }
}

/* Random byte streams must never produce a packet with a bad CRC, overflow a
 * buffer (ASan) or hang. */
static void test_rx_fuzz(void)
{
    proto_rx_t rx;
    packet_t q;
    unsigned long i, packets = 0;
    proto_rx_init(&rx);
    for (i = 0; i < 2000000; i++) {
        uint8_t b = (uint8_t)rnd();
        if ((rnd() & 63) == 0) b = 0;
        if (proto_rx_feed(&rx, b, &q) == PROTO_RX_PACKET) packets++;
    }
    /* A random frame passes the CRC with p ~ 2^-16; seeing a handful is
     * expected and is exactly why the payload is validated again above. */
    printf("  rx fuzz: 2M random bytes -> %lu frames passed CRC by chance "
           "(crc_err=%lu cobs_err=%lu runts=%lu overflow=%lu)\n",
           packets, (unsigned long)rx.stats.crc_errors, (unsigned long)rx.stats.cobs_errors,
           (unsigned long)rx.stats.runts, (unsigned long)rx.stats.overflows);
    CHECK(packets < 10, "too many random frames accepted: %lu", packets);
}

int main(void)
{
    test_crc();
    test_crc_hamming_distance();
    test_cobs_vectors();
    test_cobs_random();
    test_cobs_rejects();
    test_packet_roundtrip();
    test_eval_rsp_codec();
    test_rx_errors();
    test_rx_fuzz();
    CHECK_DONE("test_proto");
}
