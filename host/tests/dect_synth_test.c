/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Tests of the host DECT air generator. Expected values come from ETSI EN 300 175-2 V2.9.1
 * (https://www.etsi.org/deliver/etsi_en/300100_300199/30017502/02.09.01_60/en_30017502v020901p.pdf),
 * EN 300 175-3 V2.9.1
 * (https://www.etsi.org/deliver/etsi_en/300100_300199/30017503/02.09.01_60/en_30017503v020901p.pdf),
 * docs/research/phy-mac-spec.md section 11 (R-CRC values made by scripts that are not this code) and
 * closed-form arithmetic. The demodulator used here is a plain phase difference, local to this file.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dect_synth.h"

#define PI 3.14159265358979323846
#define FS 16000000.0
#define SYMBOL (16000000.0 / 1152000.0) /* samples per symbol: 13.888.. */
#define NBUF 16384u
#define SENTINEL 0xA5A5A5A5u

static int failures;
static int checks;

#define CHECK(cond)                                                \
    do {                                                           \
        checks++;                                                  \
        if (!(cond)) {                                             \
            failures++;                                            \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                          \
    } while (0)

#define CHECK_NEAR(value, expected, tol)                                                      \
    do {                                                                                      \
        double v_ = (value);                                                                  \
        double e_ = (expected);                                                               \
        checks++;                                                                             \
        if (!(fabs(v_ - e_) <= (tol))) {                                                      \
            failures++;                                                                       \
            printf("FAIL %s:%d: %s = %.6f, expected %.6f +- %.6f\n", __FILE__, __LINE__,      \
                   #value, v_, e_, (double)(tol));                                            \
        }                                                                                     \
    } while (0)

/* Literal carrier offsets from the LO, Hz (docs/ARCHITECTURE.md section 4). */
static const double carrier_offset[5] = {-2592000.0, -864000.0, 864000.0, 2592000.0, 4320000.0};

static uint32_t buf_a[NBUF];
static uint32_t buf_b[NBUF];
static uint32_t buf_c[NBUF];
static double disc[NBUF];

static dect_synth_burst_t base_burst(void)
{
    static const uint8_t tail[5] = {0x00, 0x4E, 0xB4, 0xBD, 0x50};
    dect_synth_burst_t b;

    memset(&b, 0, sizeof b);
    b.start_sample = 1000.0;
    b.amplitude = 400.0;
    b.carrier = 2;
    b.direction = DECT_DIR_FP;
    b.header = 0x6E;
    memcpy(b.tail, tail, sizeof tail);
    b.seed = 7;
    return b;
}

static dect_status_t render(const dect_synth_channel_t *ch, const dect_synth_burst_t *bursts,
                            size_t n, int64_t first, uint32_t *words, size_t count)
{
    static const dect_synth_channel_t clean = {0};

    return dect_synth_render(ch != NULL ? ch : &clean, bursts, n, first, words, count);
}

static double mag(uint32_t w)
{
    double i = dect_iq_i(w);
    double q = dect_iq_q(w);

    return sqrt(i * i + q * q);
}

/* disc[n] = frequency (Hz, relative to offset_hz) between samples n-1 and n, so at time n - 0.5. */
static void discriminate(const uint32_t *w, size_t count, double offset_hz)
{
    size_t n;

    disc[0] = 0.0;
    for (n = 1; n < count; n++) {
        double i0 = dect_iq_i(w[n - 1]);
        double q0 = dect_iq_q(w[n - 1]);
        double i1 = dect_iq_i(w[n]);
        double q1 = dect_iq_q(w[n]);
        double d = atan2(q1 * i0 - i1 * q0, i1 * i0 + q1 * q0) - 2.0 * PI * offset_hz / FS;

        while (d > PI) {
            d -= 2.0 * PI;
        }
        while (d < -PI) {
            d += 2.0 * PI;
        }
        disc[n] = d * FS / (2.0 * PI);
    }
}

static double disc_at(double t)
{
    double m = t + 0.5;
    size_t n = (size_t)floor(m);
    double f = m - floor(m);

    return disc[n] * (1.0 - f) + disc[n + 1] * f;
}

/* Number of symbol-centre decisions that differ from `bits`; first_t is where bits[0] begins. */
static size_t bit_errors(const uint8_t *bits, size_t nbits, double first_t, double symbol)
{
    size_t k;
    size_t errors = 0;

    for (k = 0; k < nbits; k++) {
        int bit = disc_at(first_t + ((double)k + 0.5) * symbol) > 0.0;

        errors += (bit != bits[k]);
    }
    return errors;
}

/* ---- independent R-CRC check, EN 300 175-3 clause 6.2.5.2 ------------------------------------ */

/* Invert r63, then long-divide the 64 bits by x^16 + x^10 + x^8 + x^7 + x^3 + 1. */
static int acrc_divides(const uint8_t *a)
{
    static const uint8_t g[17] = {1, 0, 0, 0, 0, 0, 1, 0, 1, 1, 0, 0, 0, 1, 0, 0, 1};
    uint8_t w[64];
    size_t i;
    size_t j;
    int rest = 0;

    memcpy(w, a, sizeof w);
    w[63] ^= 1u;
    for (i = 0; i + 16 < 64; i++) {
        if (w[i] != 0) {
            for (j = 0; j < 17; j++) {
                w[i + j] ^= g[j];
            }
        }
    }
    for (i = 0; i < 64; i++) {
        rest |= w[i];
    }
    return rest == 0;
}

static uint32_t bits_to_u32(const uint8_t *bits, size_t n)
{
    uint32_t v = 0;
    size_t i;

    for (i = 0; i < n; i++) {
        v = (v << 1) | bits[i];
    }
    return v;
}

static void afield_bytes(const uint8_t *bits, uint8_t out[8])
{
    size_t i;

    for (i = 0; i < 8; i++) {
        out[i] = (uint8_t)bits_to_u32(bits + 32 + 8 * i, 8);
    }
}

/* ---- tests ------------------------------------------------------------------------------------ */

static void test_helpers(void)
{
    /* sigma = a * sqrt((16/1.152) / (2 * 10^(x/10))), worked by hand. */
    CHECK_NEAR(dect_synth_noise_sigma(100.0, 17.0), 37.2236, 0.001);
    CHECK_NEAR(dect_synth_noise_sigma(100.0, 0.0), 263.5231, 0.001);
    CHECK_NEAR(dect_synth_noise_sigma(250.0, 20.0), 65.8808, 0.001);

    /* 24 slots in 160000 samples. */
    CHECK_NEAR(dect_synth_slot_start(0, 0), 0.0, 1e-9);
    CHECK_NEAR(dect_synth_slot_start(0, 1), 6666.666666667, 1e-6);
    CHECK_NEAR(dect_synth_slot_start(1, 0), 160000.0, 1e-9);
    CHECK_NEAR(dect_synth_slot_start(3, 14), 573333.333333333, 1e-6);
    CHECK_NEAR(dect_synth_slot_start(100000, 23), 16000153333.333333, 1e-3);
}

static void test_bits_layout(void)
{
    dect_synth_burst_t b = base_burst();
    uint8_t bits[DECT_SYNTH_BITS_MAX + 4];
    uint8_t more[DECT_SYNTH_BITS_MAX + 4];
    uint8_t a[8];
    static const uint8_t expect_a[8] = {0x6E, 0x00, 0x4E, 0xB4, 0xBD, 0x50, 0x8A, 0x9E};
    size_t n = 0;
    size_t m = 0;
    size_t i;
    size_t ones = 0;

    CHECK(dect_synth_bits(&b, bits, DECT_SYNTH_BITS_MAX, &n) == DECT_OK);
    CHECK(n == 420);
    CHECK(bits_to_u32(bits, 32) == 0xAAAAE98Au); /* EN 300 175-2 clause 4.6, RFP */
    afield_bytes(bits, a);
    CHECK(memcmp(a, expect_a, 8) == 0);
    for (i = 96; i < 416; i++) {
        ones += bits[i];
    }
    CHECK(ones > 128 && ones < 192); /* random B field */

    b.direction = DECT_DIR_PP;
    CHECK(dect_synth_bits(&b, more, DECT_SYNTH_BITS_MAX, &m) == DECT_OK);
    CHECK(m == 420);
    CHECK(bits_to_u32(more, 32) == 0x55551675u); /* clause 4.6, PP */
    CHECK(memcmp(more + 32, bits + 32, 388) == 0);

    /* Z field: copy of the four X bits, EN 300 175-2 clause 4.8. */
    b.direction = DECT_DIR_FP;
    b.z_field = 1;
    CHECK(dect_synth_bits(&b, more, DECT_SYNTH_BITS_MAX, &m) == DECT_OK);
    CHECK(m == 424);
    CHECK(memcmp(more, bits, 420) == 0);
    CHECK(memcmp(more + 420, bits + 416, 4) == 0);

    /* Prolonged preamble, annex C: 16 bits continuing the pattern backwards. */
    b.prolonged_preamble = 1;
    CHECK(dect_synth_bits(&b, more, DECT_SYNTH_BITS_MAX, &m) == DECT_OK);
    CHECK(m == 440);
    CHECK(bits_to_u32(more, 16) == 0xAAAAu);
    CHECK(memcmp(more + 16, bits, 420) == 0);
    b.z_field = 0;
    b.direction = DECT_DIR_PP;
    CHECK(dect_synth_bits(&b, more, DECT_SYNTH_BITS_MAX, &m) == DECT_OK);
    CHECK(m == 436);
    CHECK(bits_to_u32(more, 16) == 0x5555u);
    CHECK(bits_to_u32(more + 16, 32) == 0x55551675u);

    /* The seed fills B and X, and nothing else. */
    b = base_burst();
    b.seed = 8;
    CHECK(dect_synth_bits(&b, more, DECT_SYNTH_BITS_MAX, &m) == DECT_OK);
    CHECK(memcmp(more, bits, 96) == 0);
    CHECK(memcmp(more + 96, bits + 96, 324) != 0);
    b.seed = 7;
    CHECK(dect_synth_bits(&b, more, DECT_SYNTH_BITS_MAX, &m) == DECT_OK);
    CHECK(memcmp(more, bits, 420) == 0);
}

static void test_bits_errors(void)
{
    dect_synth_burst_t b = base_burst();
    uint8_t bits[DECT_SYNTH_BITS_MAX];
    size_t n = 12345;

    memset(bits, 0x77, sizeof bits);
    CHECK(dect_synth_bits(&b, bits, 419, &n) == DECT_E_FULL);
    CHECK(n == 12345 && bits[0] == 0x77 && bits[418] == 0x77);
    CHECK(dect_synth_bits(NULL, bits, sizeof bits, &n) == DECT_E_ARG);
    CHECK(dect_synth_bits(&b, NULL, sizeof bits, &n) == DECT_E_ARG);
    CHECK(dect_synth_bits(&b, bits, sizeof bits, NULL) == DECT_E_ARG);
    b.direction = 2;
    CHECK(dect_synth_bits(&b, bits, sizeof bits, &n) == DECT_E_ARG);
    CHECK(n == 12345 && bits[0] == 0x77);
    b = base_burst();
    CHECK(dect_synth_bits(&b, bits, 420, &n) == DECT_OK);
    CHECK(n == 420);
}

static void test_crc(void)
{
    /* docs/research/phy-mac-spec.md section 11; the last row follows directly from the rule. */
    static const struct {
        uint8_t data[6];
        uint16_t crc;
    } v[] = {
        {{0x6E, 0x00, 0x4E, 0xB4, 0xBD, 0x50}, 0x8A9E},
        {{0x8E, 0x0A, 0x03, 0xFF, 0x02, 0x07}, 0x7AED},
        {{0x8E, 0x0A, 0x03, 0xFF, 0x02, 0x05}, 0x71FF},
        {{0x8E, 0x6F, 0x0F, 0xF9, 0x27, 0x1F}, 0x7C9E},
        {{0x8E, 0x30, 0x51, 0x10, 0xCA, 0x00}, 0xEC05},
        {{0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, 0x0001},
    };
    dect_synth_burst_t b = base_burst();
    uint8_t bits[DECT_SYNTH_BITS_MAX];
    uint8_t bad[DECT_SYNTH_BITS_MAX];
    uint8_t a[8];
    size_t n = 0;
    size_t i;
    size_t j;
    uint32_t lcg = 1;

    for (i = 0; i < sizeof v / sizeof v[0]; i++) {
        b.header = v[i].data[0];
        memcpy(b.tail, v[i].data + 1, 5);
        CHECK(dect_synth_bits(&b, bits, sizeof bits, &n) == DECT_OK);
        afield_bytes(bits, a);
        CHECK(memcmp(a, v[i].data, 6) == 0);
        CHECK((uint16_t)((a[6] << 8) | a[7]) == v[i].crc);
    }
    for (i = 0; i < 1000; i++) {
        lcg = lcg * 1664525u + 1013904223u;
        b.header = (uint8_t)(lcg >> 24);
        for (j = 0; j < 5; j++) {
            lcg = lcg * 1664525u + 1013904223u;
            b.tail[j] = (uint8_t)(lcg >> 24);
        }
        b.corrupt_crc = 0;
        CHECK(dect_synth_bits(&b, bits, sizeof bits, &n) == DECT_OK);
        CHECK(acrc_divides(bits + 32));
        b.corrupt_crc = 1;
        CHECK(dect_synth_bits(&b, bad, sizeof bad, &n) == DECT_OK);
        CHECK(!acrc_divides(bad + 32));
        CHECK(memcmp(bad, bits, 80) == 0); /* S, header and tail unchanged */
        CHECK(memcmp(bad + 96, bits + 96, 324) == 0);
    }
}

static void test_render_errors(void)
{
    dect_synth_burst_t b = base_burst();
    dect_synth_channel_t ch;
    uint32_t w[8];
    size_t i;
    int untouched = 1;

    memset(&ch, 0, sizeof ch);
    for (i = 0; i < 8; i++) {
        w[i] = SENTINEL;
    }
    CHECK(dect_synth_render(NULL, &b, 1, 0, w, 8) == DECT_E_ARG);
    CHECK(dect_synth_render(&ch, NULL, 1, 0, w, 8) == DECT_E_ARG);
    CHECK(dect_synth_render(&ch, &b, 1, 0, NULL, 8) == DECT_E_ARG);
    CHECK(dect_synth_render(&ch, &b, 1, 0, w, 0) == DECT_E_ARG);
    b.carrier = 5;
    CHECK(dect_synth_render(&ch, &b, 1, 0, w, 8) == DECT_E_ARG);
    b = base_burst();
    b.direction = 2;
    CHECK(dect_synth_render(&ch, &b, 1, 0, w, 8) == DECT_E_ARG);
    b = base_burst();
    b.amplitude = -1.0;
    CHECK(dect_synth_render(&ch, &b, 1, 0, w, 8) == DECT_E_ARG);
    b = base_burst();
    b.start_sample = (double)NAN;
    CHECK(dect_synth_render(&ch, &b, 1, 0, w, 8) == DECT_E_ARG);
    for (i = 0; i < 8; i++) {
        untouched &= (w[i] == SENTINEL);
    }
    CHECK(untouched);
    CHECK(dect_synth_render(&ch, NULL, 0, 0, w, 8) == DECT_OK);
    for (i = 0; i < 8; i++) {
        CHECK(w[i] == 0u);
    }
}

static void test_demodulates(void)
{
    uint8_t bits[DECT_SYNTH_BITS_MAX];
    uint32_t c;
    uint32_t dir;
    uint32_t pre;
    size_t n = 0;

    for (c = 0; c < 5; c++) {
        for (dir = 0; dir < 2; dir++) {
            for (pre = 0; pre < 2; pre++) {
                dect_synth_burst_t b = base_burst();
                double first_t;

                b.carrier = (uint8_t)c;
                b.direction = (uint8_t)dir;
                b.prolonged_preamble = (uint8_t)pre;
                b.z_field = (uint8_t)pre;
                b.phase_rad = 1.0 + c;
                first_t = b.start_sample - (pre ? 16.0 * SYMBOL : 0.0);
                CHECK(dect_synth_bits(&b, bits, sizeof bits, &n) == DECT_OK);
                CHECK(render(NULL, &b, 1, 0, buf_a, 8000) == DECT_OK);
                discriminate(buf_a, 8000, carrier_offset[c]);
                CHECK(bit_errors(bits, n, first_t, SYMBOL) == 0);
            }
        }
    }
}

/* EN 300 175-2 clauses 5.2.1 to 5.2.6. */
static void test_envelope(void)
{
    dect_synth_burst_t b = base_burst();
    double end = b.start_sample + 420.0 * SYMBOL;
    size_t n;
    int flat = 1;
    int held = 1;
    int quiet = 1;

    b.freq_offset_hz = 31000.0;
    CHECK(render(NULL, &b, 1, 0, buf_a, 8000) == DECT_OK);
    for (n = 0; n < 8000; n++) {
        double t = (double)n;

        if (t >= b.start_sample && t <= end) {
            flat &= fabs(mag(buf_a[n]) - 400.0) <= 1.0;
        }
        if (t > end && t <= end + 8.0) { /* 0.5 us: above NTP - 6 dB */
            held &= mag(buf_a[n]) >= 200.0;
        }
        if (t < b.start_sample - 160.0 || t > end + 160.0) { /* 10 us attack and release */
            quiet &= (buf_a[n] == 0u);
        }
    }
    CHECK(flat);
    CHECK(held);
    CHECK(quiet);
    CHECK(mag(buf_a[999]) > 0.0 && mag(buf_a[1000 - 16]) < 300.0); /* a ramp, not a step */
    /* Unmodulated carrier in the attack ramp (clause 4.9), at the carrier centre. */
    discriminate(buf_a, 8000, carrier_offset[2] + 31000.0);
    CHECK_NEAR(disc_at(980.0), 0.0, 8000.0);
}

/* EN 300 175-2 clauses 5.4.2 and 5.4.3, plus the closed form for alternating bits. */
static void test_deviation(void)
{
    dect_synth_burst_t b = base_burst();
    uint8_t bits[DECT_SYNTH_BITS_MAX];
    size_t n = 0;
    size_t k;
    double sum = 0.0;
    int used = 0;

    /* Long runs: nominal +-288 kHz in the middle of a run. a8..a23 = ones, a24..a39 = zeros. */
    b.tail[0] = 0xFF;
    b.tail[1] = 0xFF;
    b.tail[2] = 0x00;
    b.tail[3] = 0x00;
    b.tail[4] = 0x0F; /* a40..a47 = 0000 1111, the case A pattern */
    CHECK(render(NULL, &b, 1, 0, buf_a, 8000) == DECT_OK);
    discriminate(buf_a, 8000, carrier_offset[2]);
    for (k = 32 + 8 + 3; k < 32 + 8 + 13; k++) {
        CHECK_NEAR(disc_at(1000.0 + ((double)k + 0.5) * SYMBOL), 288000.0, 6000.0);
    }
    for (k = 32 + 24 + 3; k < 32 + 24 + 13; k++) {
        CHECK_NEAR(disc_at(1000.0 + ((double)k + 0.5) * SYMBOL), -288000.0, 6000.0);
    }
    /* Case A limits 259..403 kHz on the inner bits of 0000 1111. */
    for (k = 32 + 40 + 1; k < 32 + 40 + 3; k++) {
        double lo = -disc_at(1000.0 + ((double)k + 0.5) * SYMBOL);
        double hi = disc_at(1000.0 + ((double)k + 4.5) * SYMBOL);

        CHECK(lo > 259000.0 && lo < 403000.0);
        CHECK(hi > 259000.0 && hi < 403000.0);
    }
    /*
     * Alternating preamble, BT 0.5: the square wave's harmonics pass the Gaussian with gain
     * 2^(-n*n/2), so the value at a symbol centre is 4/pi * (2^-0.5 - 2^-4.5 / 3) = 0.8816 of
     * nominal, 253.9 kHz. A filter with another BT, or none, misses this.
     */
    CHECK(dect_synth_bits(&b, bits, sizeof bits, &n) == DECT_OK);
    for (k = 3; k < 13; k++) {
        double f = disc_at(1000.0 + ((double)k + 0.5) * SYMBOL);

        sum += bits[k] ? f : -f;
        used++;
    }
    CHECK_NEAR(sum / used, 253900.0, 4000.0);
}

/* Mean of (zero crossing time - nominal symbol boundary) over the alternating preamble. */
static double crossing_error(double start, double symbol)
{
    double sum = 0.0;
    int used = 0;
    size_t k;

    for (k = 2; k < 14; k++) {
        double boundary = start + (double)(k + 1) * symbol;
        double t = boundary - 4.0;
        double prev = disc_at(t);

        while (t < boundary + 4.0) {
            double next = disc_at(t + 0.25);

            if ((prev < 0.0) != (next < 0.0)) {
                sum += t + 0.25 * prev / (prev - next) - boundary;
                used++;
                break;
            }
            prev = next;
            t += 0.25;
        }
    }
    CHECK(used == 12);
    return used > 0 ? sum / used : 1e9;
}

static void test_timing(void)
{
    static const double starts[4] = {1000.0, 1000.25, 1000.5, 1000.75};
    static const double phases[3] = {0.0, 2.0, -1.2};
    size_t i;
    uint8_t bits[DECT_SYNTH_BITS_MAX];
    size_t n = 0;
    dect_synth_burst_t b;

    for (i = 0; i < 4; i++) {
        b = base_burst();
        b.start_sample = starts[i];
        CHECK(render(NULL, &b, 1, 0, buf_a, 8000) == DECT_OK);
        discriminate(buf_a, 8000, carrier_offset[2]);
        CHECK_NEAR(crossing_error(starts[i], SYMBOL), 0.0, 0.1);
    }

    /* Carrier phase at p0, whatever the carrier and prolonged preamble. */
    for (i = 0; i < 3; i++) {
        b = base_burst();
        b.phase_rad = phases[i];
        b.carrier = (uint8_t)i;
        b.prolonged_preamble = (uint8_t)(i & 1u);
        CHECK(render(NULL, &b, 1, 1000, buf_a, 1) == DECT_OK);
        CHECK_NEAR(atan2(dect_iq_q(buf_a[0]), dect_iq_i(buf_a[0])), phases[i], 0.005);
    }

    /* Moving the packet and the window together changes nothing. */
    b = base_burst();
    CHECK(render(NULL, &b, 1, 0, buf_a, 8000) == DECT_OK);
    b.start_sample += 1600000000.0;
    CHECK(render(NULL, &b, 1, 1600000000, buf_b, 8000) == DECT_OK);
    CHECK(memcmp(buf_a, buf_b, 8000 * sizeof buf_a[0]) == 0);

    /* A 2 % fast symbol clock (exaggerated) shortens the packet. */
    b = base_burst();
    b.clock_ppm = 20000.0;
    CHECK(dect_synth_bits(&b, bits, sizeof bits, &n) == DECT_OK);
    CHECK(render(NULL, &b, 1, 0, buf_a, 8000) == DECT_OK);
    discriminate(buf_a, 8000, carrier_offset[2]);
    CHECK(bit_errors(bits, n, 1000.0, SYMBOL / 1.02) == 0);
    CHECK(bit_errors(bits, n, 1000.0, SYMBOL) > 50);
    CHECK_NEAR(crossing_error(1000.0, SYMBOL / 1.02), 0.0, 0.1);
    CHECK(buf_a[(size_t)(1000.0 + 420.0 * SYMBOL / 1.02) + 161] == 0u);
    CHECK_NEAR(mag(buf_a[(size_t)(1000.0 + 420.0 * SYMBOL / 1.02) - 1]), 400.0, 1.0);
}

/* ---- spectrum --------------------------------------------------------------------------------- */

#define NFFT 16384u
static double re[NFFT];
static double im[NFFT];

static void fft(void)
{
    size_t i;
    size_t j = 0;
    size_t len;

    for (i = 1; i < NFFT; i++) {
        size_t bit = NFFT >> 1;

        for (; (j & bit) != 0; bit >>= 1) {
            j ^= bit;
        }
        j ^= bit;
        if (i < j) {
            double t = re[i];
            re[i] = re[j];
            re[j] = t;
            t = im[i];
            im[i] = im[j];
            im[j] = t;
        }
    }
    for (len = 2; len <= NFFT; len <<= 1) {
        for (i = 0; i < NFFT; i += len) {
            for (j = 0; j < len / 2; j++) {
                double wr = cos(-2.0 * PI * (double)j / (double)len);
                double wi = sin(-2.0 * PI * (double)j / (double)len);
                double xr = re[i + j + len / 2] * wr - im[i + j + len / 2] * wi;
                double xi = re[i + j + len / 2] * wi + im[i + j + len / 2] * wr;

                re[i + j + len / 2] = re[i + j] - xr;
                im[i + j + len / 2] = im[i + j] - xi;
                re[i + j] += xr;
                im[i + j] += xi;
            }
        }
    }
}

/* Power centroid in Hz, and the share of power within 1 MHz of `expect`. */
static double centroid(const uint32_t *w, size_t count, double expect, double *share)
{
    size_t n;
    double total = 0.0;
    double moment = 0.0;
    double near_power = 0.0;

    for (n = 0; n < NFFT; n++) {
        re[n] = n < count ? dect_iq_i(w[n]) : 0.0;
        im[n] = n < count ? dect_iq_q(w[n]) : 0.0;
    }
    fft();
    for (n = 0; n < NFFT; n++) {
        double f = (n < NFFT / 2 ? (double)n : (double)n - (double)NFFT) * FS / (double)NFFT;
        double p = re[n] * re[n] + im[n] * im[n];

        total += p;
        moment += p * f;
        if (fabs(f - expect) <= 1000000.0) {
            near_power += p;
        }
    }
    *share = near_power / total;
    return moment / total;
}

static void test_spectrum(void)
{
    uint32_t c;

    for (c = 0; c < 5; c++) {
        dect_synth_burst_t b = base_burst();
        double share = 0.0;
        double f0;
        double f1;

        b.carrier = (uint8_t)c;
        CHECK(render(NULL, &b, 1, 0, buf_a, 8000) == DECT_OK);
        f0 = centroid(buf_a, 8000, carrier_offset[c], &share);
        CHECK_NEAR(f0, carrier_offset[c], 50000.0);
        CHECK(share > 0.99);
        b.freq_offset_hz = 100000.0;
        CHECK(render(NULL, &b, 1, 0, buf_a, 8000) == DECT_OK);
        f1 = centroid(buf_a, 8000, carrier_offset[c] + 100000.0, &share);
        CHECK_NEAR(f1 - f0, 100000.0, 1000.0);
    }
}

/* ---- channel ---------------------------------------------------------------------------------- */

static void test_noise(void)
{
    dect_synth_channel_t ch;
    double si = 0.0;
    double sq = 0.0;
    double sii = 0.0;
    double sqq = 0.0;
    double siq = 0.0;
    double lag = 0.0;
    double prev = 0.0;
    size_t within = 0;
    size_t total = 0;
    size_t block;
    size_t n;

    memset(&ch, 0, sizeof ch);
    ch.noise_sigma = 40.0;
    ch.seed = 3;
    for (block = 0; block < 8; block++) {
        CHECK(render(&ch, NULL, 0, (int64_t)(block * NBUF), buf_a, NBUF) == DECT_OK);
        for (n = 0; n < NBUF; n++) {
            double i = dect_iq_i(buf_a[n]);
            double q = dect_iq_q(buf_a[n]);

            si += i;
            sq += q;
            sii += i * i;
            sqq += q * q;
            siq += i * q;
            lag += i * prev;
            prev = i;
            within += fabs(i) <= 40.0;
            total++;
        }
    }
    CHECK_NEAR(si / total, 0.0, 0.6);
    CHECK_NEAR(sq / total, 0.0, 0.6);
    CHECK_NEAR(sqrt(sii / total), 40.0, 2.0); /* within 5 % */
    CHECK_NEAR(sqrt(sqq / total), 40.0, 2.0);
    CHECK_NEAR(siq / total / 1600.0, 0.0, 0.02);
    CHECK_NEAR(lag / total / 1600.0, 0.0, 0.02);
    CHECK_NEAR((double)within / total, 0.69, 0.015); /* 2*Phi(40.5/40)-1 = 0.689 after rounding */

    CHECK(render(&ch, NULL, 0, 0, buf_a, 1000) == DECT_OK);
    CHECK(render(&ch, NULL, 0, 0, buf_b, 1000) == DECT_OK);
    CHECK(memcmp(buf_a, buf_b, 1000 * sizeof buf_a[0]) == 0);
    ch.seed = 4;
    CHECK(render(&ch, NULL, 0, 0, buf_b, 1000) == DECT_OK);
    CHECK(memcmp(buf_a, buf_b, 1000 * sizeof buf_a[0]) != 0);
}

static void test_dc_iq_clip(void)
{
    dect_synth_burst_t b = base_burst();
    dect_synth_channel_t ch;
    size_t n;
    int ok = 1;
    int nowrap = 1;
    int hi = 0;
    int lo = 0;
    int junk = 0;

    /* Rounding to nearest. */
    memset(&ch, 0, sizeof ch);
    ch.dc_i = 40.4;
    ch.dc_q = -40.6;
    CHECK(render(&ch, NULL, 0, 0, buf_a, 4) == DECT_OK);
    CHECK(dect_iq_i(buf_a[0]) == 40 && dect_iq_q(buf_a[0]) == -41);
    CHECK((buf_a[0] >> 20) == 0u);
    ch.dc_i = 2000.0;
    ch.dc_q = -2000.0;
    CHECK(render(&ch, NULL, 0, 0, buf_a, 4) == DECT_OK);
    CHECK(dect_iq_i(buf_a[0]) == 511 && dect_iq_q(buf_a[0]) == -512);

    /* Q = gain * (q cos e + i sin e), then DC. */
    memset(&ch, 0, sizeof ch);
    ch.iq_gain_imbalance_db = 1.0;
    ch.iq_phase_error_deg = 5.0;
    ch.dc_i = 40.0;
    ch.dc_q = -40.0;
    b.amplitude = 300.0;
    CHECK(render(NULL, &b, 1, 0, buf_a, 8000) == DECT_OK);
    CHECK(render(&ch, &b, 1, 0, buf_b, 8000) == DECT_OK);
    for (n = 0; n < 8000; n++) {
        double i = dect_iq_i(buf_a[n]);
        double q = dect_iq_q(buf_a[n]);
        double g = 1.1220184543; /* 10^(1/20) */
        double e = 5.0 * PI / 180.0;

        ok &= fabs(dect_iq_i(buf_b[n]) - (i + 40.0)) <= 1.0;
        ok &= fabs(dect_iq_q(buf_b[n]) - (g * (q * cos(e) + i * sin(e)) - 40.0)) <= 1.7;
    }
    CHECK(ok);

    /* swap_iq and junk_high_bits. */
    memset(&ch, 0, sizeof ch);
    ch.swap_iq = 1;
    CHECK(render(&ch, &b, 1, 0, buf_b, 8000) == DECT_OK);
    ok = 1;
    for (n = 0; n < 8000; n++) {
        ok &= dect_iq_i(buf_b[n]) == dect_iq_q(buf_a[n]);
        ok &= dect_iq_q(buf_b[n]) == dect_iq_i(buf_a[n]);
    }
    CHECK(ok);
    memset(&ch, 0, sizeof ch);
    ch.junk_high_bits = 1;
    CHECK(render(&ch, &b, 1, 0, buf_b, 8000) == DECT_OK);
    ok = 1;
    for (n = 0; n < 8000; n++) {
        ok &= (buf_b[n] & 0xFFFFFu) == buf_a[n];
        junk += (buf_b[n] >> 20) != 0u;
    }
    CHECK(ok);
    CHECK(junk > 7900);

    /* Clipping at 700: the same signs as at 400, pinned at the rails, never wrapped. */
    b.amplitude = 400.0;
    CHECK(render(NULL, &b, 1, 0, buf_a, 8000) == DECT_OK);
    b.amplitude = 700.0;
    CHECK(render(NULL, &b, 1, 0, buf_b, 8000) == DECT_OK);
    for (n = 0; n < 8000; n++) {
        int i4 = dect_iq_i(buf_a[n]);
        int i7 = dect_iq_i(buf_b[n]);
        double want = 1.75 * i4;

        want = want > 511.0 ? 511.0 : (want < -512.0 ? -512.0 : want);
        nowrap &= fabs(i7 - want) <= 2.0;
        hi += i7 == 511;
        lo += i7 == -512;
    }
    CHECK(nowrap);
    CHECK(hi > 100 && lo > 100);
}

static void test_fade_echo_sum(void)
{
    dect_synth_burst_t b = base_burst();
    dect_synth_burst_t two[2];
    size_t n;
    int ok = 1;
    double last = 1000.0 + 419.5 * SYMBOL;

    b.fade_db = -12.0;
    CHECK(render(NULL, &b, 1, 0, buf_a, 8000) == DECT_OK);
    CHECK_NEAR(mag(buf_a[1007]), 400.0, 2.0);                      /* first symbol */
    CHECK_NEAR(mag(buf_a[(size_t)((1007.0 + last) / 2.0)]), 200.5, 2.0); /* -6 dB half way */
    CHECK_NEAR(mag(buf_a[(size_t)last]), 100.5, 2.0);              /* -12 dB */

    /* The echo is a second copy, later, scaled and turned. */
    b = base_burst();
    b.amplitude = 300.0;
    two[0] = b;
    two[1] = b;
    two[1].start_sample += 32.5;
    two[1].amplitude = 150.0;
    two[1].phase_rad = 2.0;
    b.echo_gain = 0.5;
    b.echo_delay_samples = 32.5;
    b.echo_phase_rad = 2.0;
    CHECK(render(NULL, &b, 1, 0, buf_a, 8000) == DECT_OK);
    CHECK(render(NULL, two, 2, 0, buf_b, 8000) == DECT_OK);
    for (n = 0; n < 8000; n++) {
        ok &= abs(dect_iq_i(buf_a[n]) - dect_iq_i(buf_b[n])) <= 1;
        ok &= abs(dect_iq_q(buf_a[n]) - dect_iq_q(buf_b[n])) <= 1;
    }
    CHECK(ok);
    CHECK(mag(buf_a[1000 + 5833 + 45]) > 0.0); /* the echo outlasts the direct path's ramp */

    /* Two carriers at once add; a base in slot 2 and a handset in slot 14 do not touch. */
    two[0] = base_burst();
    two[0].amplitude = 200.0;
    two[1] = two[0];
    two[1].carrier = 3;
    two[1].start_sample = 1700.0;
    two[1].direction = DECT_DIR_PP;
    CHECK(render(NULL, &two[0], 1, 0, buf_a, 8000) == DECT_OK);
    CHECK(render(NULL, &two[1], 1, 0, buf_b, 8000) == DECT_OK);
    CHECK(render(NULL, two, 2, 0, buf_c, 8000) == DECT_OK);
    ok = 1;
    for (n = 0; n < 8000; n++) {
        ok &= abs(dect_iq_i(buf_c[n]) - dect_iq_i(buf_a[n]) - dect_iq_i(buf_b[n])) <= 1;
        ok &= abs(dect_iq_q(buf_c[n]) - dect_iq_q(buf_a[n]) - dect_iq_q(buf_b[n])) <= 1;
    }
    CHECK(ok);
    two[0].start_sample = dect_synth_slot_start(0, 2);
    two[1].start_sample = dect_synth_slot_start(0, 14);
    CHECK(render(NULL, two, 2, 93000, buf_c, NBUF) == DECT_OK);
    CHECK(buf_c[0] == 0u);                                    /* between the two */
    CHECK_NEAR(mag(buf_c[93334 + 100 - 93000]), 200.0, 1.0);  /* handset, slot 14 */
    CHECK(render(NULL, two, 2, 13000, buf_c, NBUF) == DECT_OK);
    CHECK_NEAR(mag(buf_c[13334 + 100 - 13000]), 200.0, 1.0);  /* base, slot 2 */
}

static void test_windows(void)
{
    dect_synth_burst_t b[3];
    dect_synth_channel_t ch;
    size_t at;
    size_t step = 1;
    int same = 1;
    static const int64_t origin = -500;

    b[0] = base_burst();
    b[0].start_sample = 200.3;
    b[0].fade_db = -3.0;
    b[0].echo_gain = 0.3;
    b[0].echo_delay_samples = 11.7;
    b[0].clock_ppm = -25.0;
    b[0].freq_offset_hz = -80000.0;
    b[1] = base_burst();
    b[1].start_sample = 3000.9;
    b[1].carrier = 4;
    b[1].prolonged_preamble = 1;
    b[1].z_field = 1;
    b[2] = base_burst();
    b[2].start_sample = -2500.0; /* mostly before the window */
    b[2].carrier = 0;
    memset(&ch, 0, sizeof ch);
    ch.noise_sigma = 30.0;
    ch.dc_i = 3.0;
    ch.iq_gain_imbalance_db = 0.5;
    ch.iq_phase_error_deg = -2.0;
    ch.junk_high_bits = 1;
    ch.swap_iq = 1;
    ch.seed = 11;
    CHECK(render(&ch, b, 3, origin, buf_a, 9000) == DECT_OK);
    /* Pieces of 1, 8, 15, ... samples must reproduce the whole. */
    for (at = 0; at < 9000; at += step, step += 7) {
        size_t len = at + step > 9000 ? 9000 - at : step;

        CHECK(render(&ch, b, 3, origin + (int64_t)at, buf_b, len) == DECT_OK);
        same &= memcmp(buf_b, buf_a + at, len * sizeof buf_a[0]) == 0;
    }
    CHECK(same);
}

int main(void)
{
    test_helpers();
    test_bits_layout();
    test_bits_errors();
    test_crc();
    test_render_errors();
    test_demodulates();
    test_envelope();
    test_deviation();
    test_timing();
    test_spectrum();
    test_noise();
    test_dc_iq_clip();
    test_fade_echo_sum();
    test_windows();
    printf("dect_synth_test: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
