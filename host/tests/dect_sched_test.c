/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Tests for dect_sched.h and dect_mask.h. Expected values come from those headers and from
 * docs/ARCHITECTURE.md sections 5.1 and 9, worked out by hand; none is read back from the code.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dect_mask.h"
#include "dect_sched.h"

static int failures;

#define CHECK(cond)                                                        \
    do {                                                                   \
        if (!(cond)) {                                                     \
            if (failures < 40) {                                           \
                printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
            }                                                              \
            failures++;                                                    \
        }                                                                  \
    } while (0)

#define FRAME 160000u
#define FRAME_CYC 2400000ull /* 10 ms at 240 MHz */
#define PHASE 40000u         /* 2.5 ms in ticks */
#define EPOCH 123456789ull
#define LEAD 480000u
#define SPAN 46080u
/* S and A are 96 symbols; 96 * 16e6 / 1.152e6 = 1333.3 samples. */
#define SA_SAMPLES 1334u

/* ------------------------------------------------------------------ scheduler */

static void sched_args(void)
{
    dect_sched_t s;
    dect_sched_plan_t p;
    uint64_t t = 7;

    memset(&s, 0, sizeof(s));
    CHECK(dect_sched_next(&s, EPOCH, LEAD, &p) == DECT_E_STATE);
    CHECK(dect_sched_next_at(&s, EPOCH, LEAD, 0, &p) == DECT_E_STATE);
    CHECK(dect_sched_time(&s, EPOCH, 0, &t) == DECT_E_STATE);
    CHECK(dect_sched_init(NULL, EPOCH, 0) == DECT_E_ARG);
    CHECK(dect_sched_init(&s, EPOCH, 50001) == DECT_E_ARG);
    CHECK(dect_sched_init(&s, EPOCH, -50001) == DECT_E_ARG);
    CHECK(dect_sched_init(&s, EPOCH, -50000) == DECT_OK);
    CHECK(dect_sched_init(&s, EPOCH, 50000) == DECT_OK);
    CHECK(dect_sched_next(NULL, EPOCH, LEAD, &p) == DECT_E_ARG);
    CHECK(dect_sched_next(&s, EPOCH, LEAD, NULL) == DECT_E_ARG);
    CHECK(dect_sched_next(&s, EPOCH - 1u, LEAD, &p) == DECT_E_ARG);
    CHECK(dect_sched_next_at(NULL, EPOCH, LEAD, 0, &p) == DECT_E_ARG);
    CHECK(dect_sched_next_at(&s, EPOCH, LEAD, 0, NULL) == DECT_E_ARG);
    CHECK(dect_sched_next_at(&s, EPOCH - 1u, LEAD, 0, &p) == DECT_E_ARG);
    CHECK(dect_sched_next_at(&s, EPOCH, LEAD, FRAME, &p) == DECT_E_ARG);
    CHECK(dect_sched_time(NULL, EPOCH, 0, &t) == DECT_E_ARG);
    CHECK(dect_sched_time(&s, EPOCH, 0, NULL) == DECT_E_ARG);
    CHECK(t == 7); /* nothing written on a bad argument */
}

/* At 0 ppb every start is exact: epoch + n frames + phase. */
static void sched_sweep(void)
{
    dect_sched_t s;
    dect_sched_plan_t p;
    uint64_t now = EPOCH + 1000u;
    uint64_t prev = 0;

    CHECK(dect_sched_init(&s, EPOCH, 0) == DECT_OK);
    CHECK(dect_sched_next(&s, now, LEAD, &p) == DECT_OK);
    CHECK(p.phase == 0);
    CHECK(p.at_cycles >= now + LEAD);
    CHECK(p.at_cycles - (now + LEAD) < FRAME_CYC);
    CHECK((p.at_cycles - EPOCH) % FRAME_CYC == 0);

    for (uint32_t i = 1; i <= 12u; i++) {
        prev = p.at_cycles;
        now = prev + 5u * FRAME_CYC + 100u; /* processing took just over 5 frames */
        CHECK(dect_sched_next(&s, now, LEAD, &p) == DECT_OK);
        CHECK(p.phase == i % 4u);
        CHECK((p.at_cycles - EPOCH) % FRAME_CYC == (i % 4u) * (FRAME_CYC / 4u));
        CHECK(p.at_cycles >= now + LEAD);
        /* (k + 1/4) frames with the smallest sufficient k */
        CHECK((p.at_cycles - prev) % FRAME_CYC == FRAME_CYC / 4u);
        CHECK(p.at_cycles - FRAME_CYC < now + LEAD);
    }

    /* k is at least 1 even when nothing takes any time */
    prev = p.at_cycles;
    CHECK(dect_sched_next(&s, EPOCH, 0, &p) == DECT_OK);
    CHECK(p.at_cycles - prev == FRAME_CYC + FRAME_CYC / 4u);
}

/* For k = 1..20 all 64 (phase, frame of 16) pairs appear within 64 captures. */
static void sched_multiframe(void)
{
    for (uint32_t k = 1; k <= 20u; k++) {
        dect_sched_t s;
        dect_sched_plan_t p;
        uint8_t seen[4][16];
        uint32_t distinct = 0;

        memset(seen, 0, sizeof(seen));
        CHECK(dect_sched_init(&s, EPOCH, 0) == DECT_OK);
        CHECK(dect_sched_next(&s, EPOCH, LEAD, &p) == DECT_OK);
        for (uint32_t i = 0; i < 64u; i++) {
            const uint64_t ticks = (p.at_cycles - EPOCH) / 15u;
            const uint32_t frame = (uint32_t)(ticks / FRAME);
            const uint64_t prev = p.at_cycles;

            if (p.phase < 4u && !seen[p.phase][frame % 16u]) {
                seen[p.phase][frame % 16u] = 1;
                distinct++;
            }
            /* the earliest acceptable start is just past (k - 1) + 1/4 frames after prev */
            CHECK(dect_sched_next(&s, prev + (k - 1u) * FRAME_CYC + FRAME_CYC / 4u + 1u - LEAD,
                                  LEAD, &p) == DECT_OK);
            CHECK(p.at_cycles - prev == k * FRAME_CYC + FRAME_CYC / 4u);
        }
        CHECK(distinct == 64u);
    }
}

/* Every packet position (16-sample steps over a frame) lies in one of the four capture windows. */
static void sched_coverage(void)
{
    dect_sched_t s;
    dect_sched_plan_t p;
    uint32_t start[4] = {0, 0, 0, 0};
    uint32_t uncovered = 0;
    uint64_t now = EPOCH;

    CHECK(dect_sched_init(&s, EPOCH, 0) == DECT_OK);
    for (uint32_t i = 0; i < 4u; i++) {
        CHECK(dect_sched_next(&s, now, LEAD, &p) == DECT_OK);
        start[p.phase % 4u] = (uint32_t)(((p.at_cycles - EPOCH) / 15u) % FRAME);
        now = p.at_cycles;
    }
    for (uint32_t pos = 0; pos < FRAME; pos += 16u) {
        int hit = 0;

        for (uint32_t i = 0; i < 4u; i++) {
            const uint32_t rel = (pos + FRAME - start[i]) % FRAME;

            if (rel >= 64u && rel + SA_SAMPLES + 64u <= SPAN) {
                hit = 1;
            }
        }
        if (!hit) {
            uncovered++;
        }
    }
    CHECK(uncovered == 0);
}

/* 10 ppm at 240 MHz over 10 ms is 24 cycles; positive means the crystal is fast. */
static void sched_correction(void)
{
    static const int32_t ppb[2] = {10000, -10000};
    static const uint64_t frame_cycles[2] = {2400024u, 2399976u};

    for (uint32_t c = 0; c < 2u; c++) {
        dect_sched_t s;
        dect_sched_plan_t p;
        uint64_t ticks = 0;

        CHECK(dect_sched_init(&s, EPOCH, ppb[c]) == DECT_OK);
        for (uint32_t n = 1; n < 2000u; n += 37u) {
            CHECK(dect_sched_next_at(&s, EPOCH + n * frame_cycles[c] - 100u, 100u, 0, &p) == DECT_OK);
            CHECK(p.at_cycles - EPOCH == n * frame_cycles[c]);
            CHECK(p.phase == 0);
        }
        CHECK(dect_sched_time(&s, EPOCH + 1000u * frame_cycles[c], 0, &ticks) == DECT_OK);
        CHECK(ticks == 160000000u);
        /* one day of frames: no overflow */
        CHECK(dect_sched_time(&s, EPOCH + 8640000ull * frame_cycles[c], 0, &ticks) == DECT_OK);
        CHECK(ticks == 8640000ull * FRAME);
        CHECK(dect_sched_next_at(&s, EPOCH + 8640000ull * frame_cycles[c], 0, 0, &p) == DECT_OK);
        CHECK(p.at_cycles == EPOCH + 8640000ull * frame_cycles[c]);
    }
}

static void sched_watch(void)
{
    static const uint32_t phases[5] = {0, 1, 12345, 80000, FRAME - 1u};
    dect_sched_t a;
    dect_sched_t b;
    dect_sched_plan_t pa;
    dect_sched_plan_t pb;
    dect_sched_plan_t w;
    uint64_t now = EPOCH + 7777777u;

    CHECK(dect_sched_init(&a, EPOCH, 3000) == DECT_OK);
    CHECK(dect_sched_init(&b, EPOCH, 3000) == DECT_OK);
    for (uint32_t i = 0; i < 20u; i++) {
        uint64_t ticks = 0;
        const uint32_t ph = phases[i % 5u];

        CHECK(dect_sched_next(&a, now, LEAD, &pa) == DECT_OK);
        CHECK(dect_sched_next_at(&a, now + 99u, LEAD, ph, &w) == DECT_OK);
        CHECK(dect_sched_next(&b, now, LEAD, &pb) == DECT_OK);
        CHECK(pa.at_cycles == pb.at_cycles && pa.phase == pb.phase);
        CHECK(w.at_cycles >= now + 99u + LEAD);
        CHECK(w.at_cycles - (now + 99u + LEAD) <= FRAME_CYC + 8u);
        CHECK(w.phase == 0);
        CHECK(dect_sched_time(&a, w.at_cycles, 0, &ticks) == DECT_OK);
        CHECK(ticks % FRAME == ph);
        /* and a sweep start reads back as its own phase */
        CHECK(dect_sched_time(&a, pa.at_cycles, 0, &ticks) == DECT_OK);
        CHECK(ticks % FRAME == (uint32_t)pa.phase * PHASE);
        now = pa.at_cycles + 900000u;
    }
}

static void sched_time(void)
{
    dect_sched_t s;
    uint64_t t = 99;

    CHECK(dect_sched_init(&s, EPOCH, 0) == DECT_OK);
    CHECK(dect_sched_time(&s, EPOCH, 0, &t) == DECT_OK);
    CHECK(t == 0);
    CHECK(dect_sched_time(&s, EPOCH + FRAME_CYC, 100, &t) == DECT_OK);
    CHECK(t == 160100u);
    CHECK(dect_sched_time(&s, EPOCH + FRAME_CYC, -10, &t) == DECT_OK);
    CHECK(t == 159990u);
    CHECK(dect_sched_time(&s, EPOCH + 150u, -10, &t) == DECT_OK);
    CHECK(t == 0);
    t = 99;
    CHECK(dect_sched_time(&s, EPOCH, -1, &t) == DECT_E_ARG);
    CHECK(dect_sched_time(&s, EPOCH - 1u, 0, &t) == DECT_E_ARG);
    CHECK(t == 99);
    /* a capture that started before the epoch may still have samples after it */
    CHECK(dect_sched_time(&s, EPOCH - 150u, 20, &t) == DECT_OK);
    CHECK(t == 10u);
}

/* ------------------------------------------------------------------ mask */

#define N SPAN
#define NOISE 4 /* uniform -4..4 per axis, mean power about 13 */
#define AMP 100

static uint32_t words[N];
static uint32_t out[N];
static uint32_t rng_state = 1;

static uint32_t rnd(void)
{
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    return rng_state;
}

static void noise_fill(void)
{
    for (uint32_t n = 0; n < N; n++) {
        const int16_t i = (int16_t)((int32_t)(rnd() % (2u * NOISE + 1u)) - NOISE);
        const int16_t q = (int16_t)((int32_t)(rnd() % (2u * NOISE + 1u)) - NOISE);

        words[n] = dect_iq_pack(i, q) | (rnd() & 0xFFF00000u); /* junk in bits 31:20 */
    }
}

/* Constant envelope AMP over samples [from, to): a square phase walk is enough, the mask only sees power. */
static void packet(int32_t from, int32_t to)
{
    for (int32_t n = from < 0 ? 0 : from; n < to && n < (int32_t)N; n++) {
        const uint32_t q4 = (uint32_t)n % 4u;
        const int16_t i = (int16_t)(q4 == 0u ? AMP : (q4 == 2u ? -AMP : 0));
        const int16_t q = (int16_t)(q4 == 1u ? AMP : (q4 == 3u ? -AMP : 0));

        words[n] = dect_iq_pack(i, q);
    }
}

/* Back to the noise floor, as in a level dip. */
static void dip(int32_t from, int32_t to)
{
    for (int32_t n = from; n < to; n++) {
        words[n] = dect_iq_pack((int16_t)((int32_t)(rnd() % (2u * NOISE + 1u)) - NOISE),
                                (int16_t)((int32_t)(rnd() % (2u * NOISE + 1u)) - NOISE));
    }
}

/* A flat, very low level: nothing in it can be loud. */
static void quiet(int32_t from, int32_t to)
{
    for (int32_t n = from; n < to; n++) {
        words[n] = dect_iq_pack(1, -1);
    }
}

static dect_capture_t whole(void)
{
    dect_capture_t c;

    memset(&c, 0, sizeof(c));
    c.seg[0].words = words;
    c.seg[0].count = N;
    c.segs = 1;
    return c;
}

static dect_capture_t split5(void)
{
    static const uint32_t cut[6] = {0, 1, 4999, 5300, 33333, N};
    dect_capture_t c;

    memset(&c, 0, sizeof(c));
    for (uint32_t s = 0; s < 5u; s++) {
        c.seg[s].words = words + cut[s];
        c.seg[s].count = cut[s + 1u] - cut[s];
    }
    c.segs = 5;
    return c;
}

static dect_burst_t burst_at(int32_t start)
{
    dect_burst_t b;

    memset(&b, 0, sizeof(b));
    b.start_sample = start;
    return b;
}

static dect_window_t win[DECT_MASK_WINDOWS_MAX];

static size_t windows_for(const dect_burst_t *b, size_t nb)
{
    const dect_capture_t c = whole();
    const dect_capture_t c5 = split5();
    dect_window_t w5[DECT_MASK_WINDOWS_MAX];
    size_t count = 999;
    size_t count5 = 999;

    CHECK(dect_mask_windows(&c, b, nb, win, DECT_MASK_WINDOWS_MAX, &count) == DECT_OK);
    CHECK(dect_mask_windows(&c5, b, nb, w5, DECT_MASK_WINDOWS_MAX, &count5) == DECT_OK);
    CHECK(count == count5);
    if (count == count5 && count <= DECT_MASK_WINDOWS_MAX) {
        CHECK(memcmp(win, w5, count * sizeof(win[0])) == 0);
    }
    return count <= DECT_MASK_WINDOWS_MAX ? count : 0;
}

static void mask_args(void)
{
    dect_capture_t c = whole();
    dect_capture_t bad;
    size_t count = 5;
    uint32_t power = 5;
    const dect_burst_t b = burst_at(100);

    noise_fill();
    CHECK(dect_mask_block_power(NULL, 0, &power) == DECT_E_ARG);
    CHECK(dect_mask_block_power(&c, 0, NULL) == DECT_E_ARG);
    CHECK(dect_mask_windows(NULL, &b, 1, win, 4, &count) == DECT_E_ARG);
    CHECK(dect_mask_windows(&c, NULL, 1, win, 4, &count) == DECT_E_ARG);
    CHECK(dect_mask_windows(&c, &b, 1, NULL, 4, &count) == DECT_E_ARG);
    CHECK(dect_mask_windows(&c, &b, 1, win, 0, &count) == DECT_E_ARG);
    CHECK(dect_mask_windows(&c, &b, 1, win, 4, NULL) == DECT_E_ARG);
    bad = c;
    bad.segs = 0;
    CHECK(dect_mask_windows(&bad, NULL, 0, win, 4, &count) == DECT_E_ARG);
    CHECK(dect_mask_block_power(&bad, 0, &power) == DECT_E_ARG);
    bad.segs = 6;
    CHECK(dect_mask_block_power(&bad, 0, &power) == DECT_E_ARG);
    bad = c;
    bad.seg[0].count = 0;
    CHECK(dect_mask_block_power(&bad, 0, &power) == DECT_E_ARG);
    bad = c;
    bad.seg[0].words = NULL;
    CHECK(dect_mask_block_power(&bad, 0, &power) == DECT_E_ARG);
    bad = c;
    bad.seg[0].count = DECT_CAPTURE_SAMPLES_MAX + 1u;
    CHECK(dect_mask_block_power(&bad, 0, &power) == DECT_E_ARG);
    CHECK(dect_mask_read(NULL, NULL, 0, 0, 1, out) == DECT_E_ARG);
    CHECK(dect_mask_read(&c, NULL, 1, 0, 1, out) == DECT_E_ARG);
    CHECK(dect_mask_read(&c, NULL, 0, 0, 1, NULL) == DECT_E_ARG);
    CHECK(dect_mask_read(&c, NULL, 0, N - 1u, 2, out) == DECT_E_ARG);
    CHECK(dect_mask_read(&c, NULL, 0, 1, 0xFFFFFFFFu, out) == DECT_E_ARG);
    CHECK(count == 5 && power == 5);
}

static void mask_power(void)
{
    dect_capture_t c = whole();
    uint32_t power = 0;

    for (uint32_t n = 0; n < N; n++) {
        words[n] = dect_iq_pack(3, -4) | 0xABC00000u;
    }
    CHECK(dect_mask_block_power(&c, 0, &power) == DECT_OK);
    CHECK(power == 25u);
    CHECK(dect_mask_block_power(&c, 287, &power) == DECT_OK); /* 46080 / 160 = 288 blocks */
    CHECK(power == 25u);
    CHECK(dect_mask_block_power(&c, 288, &power) == DECT_E_RANGE);
    CHECK(dect_mask_block_power(&c, 0xFFFFFFFFu, &power) == DECT_E_RANGE);
    c.seg[0].count = 170; /* a short last block of 10 samples */
    for (uint32_t n = 160; n < 170u; n++) {
        words[n] = dect_iq_pack(-512, -512);
    }
    CHECK(dect_mask_block_power(&c, 1, &power) == DECT_OK);
    CHECK(power == 524288u);
    CHECK(dect_mask_block_power(&c, 2, &power) == DECT_E_RANGE);
}

static void mask_decoded(void)
{
    const dect_capture_t c = whole();
    const dect_burst_t b = burst_at(5000);
    size_t count;

    noise_fill();
    packet(5000, 5000 + 5889); /* a P32 packet is 424 symbols */
    count = windows_for(&b, 1);
    CHECK(count == 1);
    CHECK(win[0].start == 4760 && win[0].len == 1601); /* [5000 - 240, 5000 + 1361) */
    CHECK(dect_mask_read(&c, win, count, 0, N, out) == DECT_OK);
    for (uint32_t n = 0; n < N; n++) {
        CHECK(out[n] == ((n >= 4760u && n < 6361u) ? (words[n] & 0xFFFFFu) : 0u));
    }
    /* a partial read gives the same samples */
    memset(out, 0xFF, sizeof(out));
    CHECK(dect_mask_read(&c, win, count, 4750, 20, out) == DECT_OK);
    for (uint32_t n = 0; n < 20u; n++) {
        CHECK(out[n] == (n >= 10u ? (words[4750u + n] & 0xFFFFFu) : 0u));
    }
    CHECK(out[20] == 0xFFFFFFFFu);
    CHECK(dect_mask_read(&c, NULL, 0, 4750, 3000, out) == DECT_OK);
    for (uint32_t n = 0; n < 3000u; n++) {
        CHECK(out[n] == 0u);
    }

    /* the prolonged preamble starts 16 symbols (222 samples) before p0: still one window */
    noise_fill();
    packet(5000 - 222, 5000 + 5889);
    CHECK(windows_for(&b, 1) == 1);
    CHECK(win[0].start == 4760 && win[0].len == 1601);
}

static void mask_undecoded(void)
{
    noise_fill();
    packet(10000, 10000 + 5889);
    CHECK(windows_for(NULL, 0) == 1);
    CHECK(win[0].start == 9920 && win[0].len == 1280); /* block 62 holds sample 10000 */

    /* no B-field symbol, wherever the packet starts: nothing from symbol 96 (1333 samples) on */
    for (int32_t first = 1000; first < 1000 + 640; first += 7) {
        size_t count;

        quiet(0, N);
        packet(first, first + 5889);
        count = windows_for(NULL, 0);
        CHECK(count == 1);
        if (count == 1) {
            CHECK(win[0].start + win[0].len <= (uint32_t)first + 1333u);
            /* and the preamble, the S field and most of the A field are kept, for debugging */
            CHECK(win[0].start <= (uint32_t)first && win[0].start + win[0].len >= (uint32_t)first + 1120u);
        }
    }
}

/* Above the noise floor, but not loud: mean power 25 against about 13 of noise. */
static void faint(int32_t from, int32_t to)
{
    for (int32_t n = from; n < to; n++) {
        const uint32_t q4 = (uint32_t)n % 4u;
        const int16_t i = (int16_t)(q4 == 0u ? 5 : (q4 == 2u ? -5 : 0));
        const int16_t q = (int16_t)(q4 == 1u ? 5 : (q4 == 3u ? -5 : 0));

        words[n] = dect_iq_pack(i, q);
    }
}

/* A weak packet that only turns loud inside its B field (fading) must not open a window there. */
static void mask_weak_packet(void)
{
    noise_fill();
    faint(9920, 13000); /* from a block boundary */
    packet(13000, 15889);
    CHECK(windows_for(NULL, 0) == 1);
    CHECK(win[0].start == 9920 && win[0].len == 1280);

    /* it was already weak when the capture began: nothing at all */
    noise_fill();
    faint(0, 3000);
    packet(3000, 5889);
    CHECK(windows_for(NULL, 0) == 0);
}

/* LO leakage: a constant added to every sample. */
static void add_dc(int16_t dc_i, int16_t dc_q)
{
    for (uint32_t n = 0; n < N; n++) {
        words[n] = dect_iq_pack((int16_t)(dect_iq_i(words[n]) + dc_i), (int16_t)(dect_iq_q(words[n]) + dc_q));
    }
}

/*
 * A DC offset larger than a packet's amplitude (|DC| 57, packet 40) must not hide the packet from the
 * energy windows: blocks are compared by their power about the capture's mean.
 */
static void mask_dc(void)
{
    noise_fill();
    for (int32_t n = 10000; n < 10000 + 5889; n++) {
        const uint32_t q4 = (uint32_t)n % 4u;
        const int16_t i = (int16_t)(q4 == 0u ? 40 : (q4 == 2u ? -40 : 0));
        const int16_t q = (int16_t)(q4 == 1u ? 40 : (q4 == 3u ? -40 : 0));

        words[n] = dect_iq_pack(i, q);
    }
    add_dc(40, -40);
    CHECK(windows_for(NULL, 0) == 1);
    CHECK(win[0].start == 9920 && win[0].len == 1280);

    /* noise alone, and a capture that starts mid-packet, stay shut with the same offset */
    noise_fill();
    add_dc(-40, 40);
    CHECK(windows_for(NULL, 0) == 0);
    noise_fill();
    packet(0, 3000);
    add_dc(40, -40);
    CHECK(windows_for(NULL, 0) == 0);
}

/* A constant-envelope packet of amplitude `amp` over samples [from, to), with no noise in it. */
static void weak_packet(int32_t from, int32_t to, int16_t amp)
{
    for (int32_t n = from; n < to && n < (int32_t)N; n++) {
        const uint32_t q4 = (uint32_t)n % 4u;
        const int16_t i = (int16_t)(q4 == 0u ? amp : (q4 == 2u ? -amp : 0));
        const int16_t q = (int16_t)(q4 == 1u ? amp : (q4 == 3u ? -amp : 0));

        words[n] = dect_iq_pack(i, q);
    }
}

/*
 * The firmware's `envelope` command. |DC| 57 and packets of amplitude 20 to 40: with the DC counted, a packet
 * needs amplitude^2 > 3 * (|DC|^2 + noise) to be 4 times the quietest block, about 100 here. About the mean
 * it needs only to be 4 times the noise, which is about 13.
 * Block 62 starts at sample 9920 and block 99, which holds the packet's last sample 15888, ends at 16000.
 */
static void mask_envelope_dc(void)
{
    static dect_envelope_t env;
    static dect_envelope_t env5;
    const dect_capture_t c = whole();
    const dect_capture_t c5 = split5();

    for (int16_t amp = 20; amp <= 40; amp = (int16_t)(amp + 10)) {
        const uint32_t a2 = (uint32_t)(amp * amp);

        noise_fill();
        weak_packet(10000, 10000 + 5889, amp);
        add_dc(40, -40);
        CHECK(dect_mask_envelope(&c, &env) == DECT_OK);
        CHECK(env.runs == 1);
        CHECK(env.run[0].first_block == 62 && env.run[0].blocks == 38);
        CHECK(env.run[0].peak >= a2 - 2u && env.run[0].peak <= a2 + 2u);
        CHECK(env.quietest > 0u && env.quietest < 20u);
        CHECK(env.loudest == env.run[0].peak);
        CHECK(dect_mask_envelope(&c5, &env5) == DECT_OK);
        CHECK(memcmp(&env, &env5, sizeof(env)) == 0);
    }
    noise_fill();
    add_dc(-40, 40);
    CHECK(dect_mask_envelope(&c, &env) == DECT_OK);
    CHECK(env.runs == 0);
}

static void mask_envelope_runs(void)
{
    static dect_envelope_t env;
    dect_capture_t c = whole();

    CHECK(dect_mask_envelope(NULL, &env) == DECT_E_ARG);
    CHECK(dect_mask_envelope(&c, NULL) == DECT_E_ARG);
    c.segs = 0;
    env.runs = 7;
    CHECK(dect_mask_envelope(&c, &env) == DECT_E_ARG);
    CHECK(env.runs == 7);
    c.segs = 1;

    /* a run that reaches the end of the capture is closed there: blocks 280 to 287 */
    noise_fill();
    packet(280 * 160, N);
    CHECK(dect_mask_envelope(&c, &env) == DECT_OK);
    CHECK(env.runs == 1 && env.run[0].first_block == 280 && env.run[0].blocks == 8);
    CHECK(env.run[0].peak == AMP * AMP);

    /* 20 one-block runs: all counted, the first 16 kept */
    noise_fill();
    for (int32_t k = 0; k < 20; k++) {
        packet((10 + 4 * k) * 160, (11 + 4 * k) * 160);
    }
    CHECK(dect_mask_envelope(&c, &env) == DECT_E_FULL);
    CHECK(env.runs == 20);
    CHECK(env.run[0].first_block == 10 && env.run[15].first_block == 70 && env.run[15].blocks == 1);
}

static void mask_quiet_cases(void)
{
    noise_fill();
    CHECK(windows_for(NULL, 0) == 0); /* noise only */

    /* capture starts mid-packet */
    noise_fill();
    packet(0, 3000);
    CHECK(windows_for(NULL, 0) == 0);

    /* mid-packet at the start, with a dip inside it: still nothing within the 400 us hold-off */
    noise_fill();
    packet(0, 5500);
    dip(3200, 3520);
    CHECK(windows_for(NULL, 0) == 0);

    /* a long steady carrier */
    noise_fill();
    packet(5000, N);
    CHECK(windows_for(NULL, 0) == 1);
    CHECK(win[0].len == 1280);
    noise_fill();
    packet(0, N);
    CHECK(windows_for(NULL, 0) == 0);
}

static void mask_holdoff(void)
{
    const dect_burst_t b = burst_at(5000);

    noise_fill();
    packet(1000, 2000);
    packet(4000, 5000); /* 3000 samples later: held off */
    packet(20000, 21000);
    CHECK(windows_for(NULL, 0) == 2);
    CHECK(win[0].start == 960 && win[1].start == 20000);

    /* a dip inside the B field of a decoded packet must not open a second window */
    noise_fill();
    packet(5000, 5000 + 5889);
    dip(8000, 8320);
    CHECK(windows_for(&b, 1) == 1);
    CHECK(win[0].start == 4760 && win[0].len == 1601);

    /* A decoded packet whose own rise fell inside another onset's hold-off: a dip in its B field
     * later than 400 us after that other onset must still not open a window. */
    noise_fill();
    packet(1000, 2000);
    packet(5000, 5000 + 5889);
    dip(8000, 8320);
    CHECK(windows_for(&b, 1) == 2);
    CHECK(win[0].start == 960 && win[0].len == 1280);
    CHECK(win[1].start == 4760 && win[1].len == 1601);
}

static void mask_merge(void)
{
    /* unsorted (grouped by carrier), two overlapping, one clipped at each end */
    const dect_burst_t b[5] = {burst_at(20000), burst_at(20500), burst_at(-100), burst_at((int32_t)N - 500),
                               burst_at(9000)};
    size_t count;

    quiet(0, N);
    count = windows_for(b, 5);
    CHECK(count == 4);
    CHECK(win[0].start == 0 && win[0].len == 1261);
    CHECK(win[1].start == 8760 && win[1].len == 1601);
    CHECK(win[2].start == 19760 && win[2].len == 2101);
    CHECK(win[3].start == N - 740u && win[3].len == 740u);
    {
        const dect_burst_t outside[2] = {burst_at(-5000), burst_at((int32_t)N + 5000)};

        CHECK(windows_for(outside, 2) == 0);
    }
}

static void mask_full(void)
{
    const dect_capture_t c = whole();
    const dect_burst_t b[3] = {burst_at(30000), burst_at(2000), burst_at(15000)};
    dect_window_t w[3];
    size_t count = 0;

    quiet(0, N);
    memset(w, 0x5A, sizeof(w));
    CHECK(dect_mask_windows(&c, b, 3, w, 2, &count) == DECT_E_FULL);
    CHECK(count == 2);
    CHECK(w[0].start == 1760 && w[1].start == 14760);
    CHECK(w[2].start == 0x5A5A5A5Au); /* capacity respected */
}

/* Property: whatever the scene, a kept sample lies near the start of some packet. */
static void mask_random(void)
{
    const dect_capture_t c = whole();

    for (uint32_t trial = 0; trial < 200u; trial++) {
        int32_t start[6];
        dect_burst_t b[6];
        uint32_t npk = 0;
        uint32_t nb = 0;
        int32_t t = -(int32_t)(rnd() % 6000u);
        size_t count;

        noise_fill();
        while (npk < 6u && t < (int32_t)N) {
            start[npk] = t;
            packet(t, t + 5889);
            if ((rnd() & 1u) != 0u) {
                b[nb++] = burst_at(t);
            }
            npk++;
            t += 5889 + (int32_t)(rnd() % 8000u) + 800;
        }
        count = windows_for(b, nb);
        CHECK(dect_mask_read(&c, win, count, 0, N, out) == DECT_OK);
        for (uint32_t n = 0; n < N; n++) {
            if (out[n] != 0u) {
                int near_start = 0;

                /* decoded: up to DECT_MASK_SYNC_TAIL_SAMPLES; not decoded: the B field never */
                for (uint32_t p = 0; p < npk; p++) {
                    int32_t end = 1333;

                    for (uint32_t k = 0; k < nb; k++) {
                        if (b[k].start_sample == start[p]) {
                            end = 1361;
                        }
                    }
                    if ((int32_t)n >= start[p] - 400 && (int32_t)n < start[p] + end) {
                        near_start = 1;
                    }
                }
                CHECK(near_start);
            }
        }
    }
}

int main(void)
{
    sched_args();
    sched_sweep();
    sched_multiframe();
    sched_coverage();
    sched_correction();
    sched_watch();
    sched_time();
    mask_args();
    mask_power();
    mask_decoded();
    mask_undecoded();
    mask_weak_packet();
    mask_quiet_cases();
    mask_holdoff();
    mask_merge();
    mask_full();
    mask_random();
    mask_dc();
    mask_envelope_dc();
    mask_envelope_runs();
    printf("dect_sched_test: %d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
