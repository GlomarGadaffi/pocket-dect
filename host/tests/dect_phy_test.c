/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Host tests of the receive PHY: gates P1 to P9 of docs/ARCHITECTURE.md section 9, a DC offset on a weak
 * packet, images and clipping products, the header's contract, a sensitivity sweep and an estimate of the work per capture.
 *
 * The modulator below is the test's own and is deliberately minimal. Its constants come from the
 * specification as quoted in docs/research/phy-mac-spec.md, never from the receiver:
 *   section 3: 1152 ksymbol/s, GFSK BT 0.5, deviation 288 kHz, 1 = +f, 0 = -f
 *   section 4: S 32 bits, A 64, B 320, X 4
 *   section 5: S field 0xAAAAE98A (base), 0x55551675 (handset), first bit = MSB
 *   section 7: R-CRC 0x0589, last bit inverted; worked example 6E004EB4BD50 -> 8A9E
 * The phase is exact (the Gaussian pulse has a closed-form integral), so symbol timing can be any
 * fraction of a sample.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "dect_phy.h"
#include "dect_tracker.h"

#define PI 3.14159265358979323846
#define FS_HZ 16000000.0
#define SYM_SAMPLES (125.0 / 9.0) /* 16e6 / 1152e3 */
#define DEVIATION_HZ 288000.0

#define S_FP 0xAAAAE98Au
#define S_PP 0x55551675u

#define P00_BITS 96u
#define P32_BITS 420u
#define BITS_MAX 424u
#define LEAD_SYMS 4 /* modulated symbols before p0 and after the last bit, under the ramps */

#define CAP_MAX DECT_SPAN_SAMPLES
#define OUT_MAX 64u

static int failures;

#define CHECK(cond, ...)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            failures++;                                                                            \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                            \
            printf(__VA_ARGS__);                                                                   \
            printf("\n");                                                                          \
        }                                                                                          \
    } while (0)

/* ---- random numbers ---------------------------------------------------------------------- */

static uint64_t rng_state = 0x243F6A8885A308D3ull;

static uint32_t rnd32(void)
{
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return (uint32_t)(rng_state >> 16);
}

static double rnd_unit(void)
{
    return ((double)rnd32() + 0.5) / 4294967296.0;
}

static double rnd_range(double lo, double hi)
{
    return lo + (hi - lo) * rnd_unit();
}

static double rnd_gauss(void)
{
    static int have;
    static double spare;
    double r;
    double t;

    if (have) {
        have = 0;
        return spare;
    }
    r = sqrt(-2.0 * log(rnd_unit()));
    t = 2.0 * PI * rnd_unit();
    spare = r * sin(t);
    have = 1;
    return r * cos(t);
}

/* ---- R-CRC, for gate P3 ------------------------------------------------------------------ */

static uint16_t spec_rcrc(const uint8_t *data, size_t n)
{
    uint32_t reg = 0u;
    size_t k;
    int bit;

    for (k = 0; k < n; k++) {
        for (bit = 7; bit >= 0; bit--) {
            uint32_t fb = ((reg >> 15) ^ ((uint32_t)data[k] >> bit)) & 1u;

            reg = (reg << 1) & 0xFFFFu;
            if (fb != 0u) {
                reg ^= 0x0589u;
            }
        }
    }
    return (uint16_t)(reg ^ 1u);
}

static int crc_good(const uint8_t *a)
{
    return spec_rcrc(a, 6) == (uint16_t)(((uint32_t)a[6] << 8) | a[7]);
}

/* ---- modulator and channel --------------------------------------------------------------- */

typedef struct {
    double start;    /* sample at which p0 begins */
    double freq_hz;  /* offset from the nominal carrier */
    double ppm;      /* symbol rate error, positive = faster */
    double amp;      /* LSB */
    double phase;    /* radians */
    uint32_t carrier;
    uint32_t dir;
    uint32_t nbits;
    uint8_t bits[BITS_MAX];
} pkt_t;

static double sig_i[CAP_MAX];
static double sig_q[CAP_MAX];

static void pkt_random(pkt_t *p, uint32_t carrier, uint32_t dir, uint32_t nbits)
{
    uint32_t sync = (dir == (uint32_t)DECT_DIR_FP) ? S_FP : S_PP;
    uint32_t k;

    memset(p, 0, sizeof *p);
    p->carrier = carrier;
    p->dir = dir;
    p->nbits = nbits;
    p->amp = 100.0;
    p->phase = rnd_range(0.0, 2.0 * PI);
    for (k = 0; k < nbits; k++) {
        p->bits[k] = (k < 32u) ? (uint8_t)((sync >> (31u - k)) & 1u) : (uint8_t)(rnd32() & 1u);
    }
}

static void pkt_afield(const pkt_t *p, uint8_t a[8])
{
    uint32_t k;

    memset(a, 0, 8);
    for (k = 0; k < 64u; k++) {
        a[k / 8u] = (uint8_t)(a[k / 8u] | (p->bits[32u + k] << (7u - (k % 8u))));
    }
}

/* Integral of erf(u / c). */
static double ierf(double u, double c)
{
    double x = u / c;

    if (x > 6.0) {
        return u;
    }
    if (x < -6.0) {
        return -u;
    }
    return u * erf(x) + c / sqrt(PI) * exp(-x * x);
}

/* Value of symbol k (-LEAD_SYMS .. nbits+LEAD_SYMS-1): the preamble goes on alternating before p0. */
static int sym_value(const pkt_t *p, int k)
{
    int bit;

    if (k < 0) {
        bit = ((-k) % 2 == 1) ? !p->bits[0] : p->bits[0];
    } else if ((uint32_t)k < p->nbits) {
        bit = p->bits[k];
    } else {
        bit = (int)((uint32_t)k & 1u);
    }
    return bit ? 1 : -1;
}

/* Add one packet to sig_i / sig_q. */
static void modulate(const pkt_t *p, size_t n_samples)
{
    double t_sym = SYM_SAMPLES / (1.0 + p->ppm * 1e-6);
    /* Gaussian filter with 3 dB bandwidth B: sigma = sqrt(ln 2) / (2 pi B), B T = 0.5. */
    double sigma = sqrt(log(2.0)) * t_sym / PI;
    double c = sigma * sqrt(2.0);
    double carrier_hz = (double)dect_carrier_offset_hz(p->carrier) + p->freq_hz;
    int k_lo = -LEAD_SYMS;
    int k_hi = (int)p->nbits + LEAD_SYMS; /* one past the last */
    static double prefix[BITS_MAX + 2 * LEAD_SYMS + 1];
    double first = p->start - t_sym;
    double last = p->start + ((double)p->nbits + 1.0) * t_sym;
    long n0 = (long)ceil(first);
    long n1 = (long)floor(last);
    long n;
    int k;

    prefix[0] = 0.0;
    for (k = k_lo; k < k_hi; k++) {
        prefix[k - k_lo + 1] = prefix[k - k_lo] + sym_value(p, k);
    }
    if (n0 < 0) {
        n0 = 0;
    }
    if (n1 >= (long)n_samples) {
        n1 = (long)n_samples - 1;
    }
    for (n = n0; n <= n1; n++) {
        double t = (double)n - p->start;
        int i0 = (int)floor(t / t_sym);
        int a = i0 - 3;
        int b = i0 + 4; /* one past the near symbols */
        double sum;
        double prev;
        double env = 1.0;
        double phi;

        if (a < k_lo) {
            a = k_lo;
        }
        if (b > k_hi) {
            b = k_hi;
        }
        /* Symbols long past add +T/2 each, symbols far ahead -T/2 each. */
        sum = (prefix[a - k_lo] - (prefix[k_hi - k_lo] - prefix[b - k_lo])) * t_sym / 2.0;
        prev = ierf(t - (double)a * t_sym, c);
        for (k = a; k < b; k++) {
            double next = ierf(t - (double)(k + 1) * t_sym, c);

            sum += (double)sym_value(p, k) * 0.5 * (prev - next);
            prev = next;
        }
        if (t < 0.0) {
            env = (t + t_sym) / t_sym;
        } else if (t > (double)p->nbits * t_sym) {
            env = ((double)(p->nbits + 1u) * t_sym - t) / t_sym;
        }
        phi = p->phase + 2.0 * PI * (DEVIATION_HZ * sum + carrier_hz * (double)n) / FS_HZ;
        sig_i[n] += p->amp * env * cos(phi);
        sig_q[n] += p->amp * env * sin(phi);
    }
}

typedef struct {
    double noise_sigma;
    double dc_i;
    double dc_q;
    double iq_gain_db;
    double iq_phase_deg;
} channel_t;

static double sigma_for(double amp, double ebn0_db)
{
    return amp * sqrt(13.889 / (2.0 * pow(10.0, ebn0_db / 10.0)));
}

static int16_t quantise(double v)
{
    double r = floor(v + 0.5);

    if (r > 511.0) {
        r = 511.0;
    }
    if (r < -512.0) {
        r = -512.0;
    }
    return (int16_t)r;
}

static void render(const pkt_t *p, size_t np, const channel_t *ch, uint32_t *words, size_t n)
{
    double g = pow(10.0, ch->iq_gain_db / 20.0);
    double cph = cos(ch->iq_phase_deg * PI / 180.0);
    double sph = sin(ch->iq_phase_deg * PI / 180.0);
    size_t k;

    memset(sig_i, 0, n * sizeof sig_i[0]);
    memset(sig_q, 0, n * sizeof sig_q[0]);
    for (k = 0; k < np; k++) {
        modulate(&p[k], n);
    }
    for (k = 0; k < n; k++) {
        double i = sig_i[k];
        double q = sig_q[k];

        if (ch->noise_sigma > 0.0) {
            i += ch->noise_sigma * rnd_gauss();
            q += ch->noise_sigma * rnd_gauss();
        }
        q = g * (q * cph + i * sph);
        /* bits 31:20 are undefined on the real radio */
        words[k] = dect_iq_pack(quantise(i + ch->dc_i), quantise(q + ch->dc_q)) | (rnd32() << 20);
    }
}

/* ---- receiver helpers -------------------------------------------------------------------- */

static dect_phy_t phy;
static uint32_t words[CAP_MAX];
static dect_burst_t out[OUT_MAX];

static void phy_setup(uint8_t mask, uint8_t max_errors)
{
    dect_phy_config_t cfg;
    dect_status_t st;

    cfg.carrier_mask = mask;
    cfg.max_sync_errors = max_errors;
    st = dect_phy_init(&phy, &cfg);
    CHECK(st == DECT_OK, "dect_phy_init returned %d", (int)st);
}

static size_t phy_run(const uint32_t *w, size_t n)
{
    dect_capture_t cap;
    size_t count = 0;
    dect_status_t st;

    memset(&cap, 0, sizeof cap);
    cap.seg[0].words = w;
    cap.seg[0].count = (uint32_t)n;
    cap.segs = 1;
    st = dect_phy_process(&phy, &cap, out, OUT_MAX, &count);
    CHECK(st == DECT_OK, "dect_phy_process returned %d", (int)st);
    return (st == DECT_OK) ? count : 0u;
}

/* The report that is this packet with all 64 A bits right, or NULL. */
static const dect_burst_t *find_pkt(const pkt_t *p, size_t count)
{
    uint8_t a[8];
    size_t k;

    pkt_afield(p, a);
    for (k = 0; k < count; k++) {
        if (out[k].carrier == p->carrier && out[k].direction == p->dir &&
            memcmp(out[k].afield, a, 8) == 0 && fabs((double)out[k].start_sample - p->start) < 100.0) {
            return &out[k];
        }
    }
    return NULL;
}

/* ---- single-packet trials ---------------------------------------------------------------- */

typedef struct {
    double ebn0_db; /* >= 100: no noise */
    double amp;
    double max_freq_hz; /* offset uniform in +-this; negative: fixed at -this or +this */
    double max_ppm;
    channel_t ch; /* noise_sigma is filled in from ebn0_db */
    uint32_t nbits;
    uint32_t trials;
} trial_t;

typedef struct {
    uint32_t good;
    uint32_t extras;       /* reports that are not the packet */
    uint32_t loud_extras;  /* ... less than 20 dB below it and above the noise */
    uint32_t mirrors;      /* ... carrying its A field inverted */
    double max_start_err;
    double max_freq_err;
    double max_power_db;
    uint32_t bad_sync_count;
} result_t;

static result_t run_trials(const trial_t *t)
{
    result_t r;
    uint32_t n;

    memset(&r, 0, sizeof r);
    for (n = 0; n < t->trials; n++) {
        static pkt_t p;
        channel_t ch = t->ch;
        const dect_burst_t *b;
        size_t len;
        size_t count;
        size_t k;

        pkt_random(&p, rnd32() % DECT_CARRIERS, rnd32() & 1u, t->nbits);
        p.amp = t->amp;
        p.start = rnd_range(64.0, 700.0);
        if (t->max_freq_hz >= 0.0) {
            p.freq_hz = rnd_range(-t->max_freq_hz, t->max_freq_hz);
        } else {
            p.freq_hz = (rnd32() & 1u) ? t->max_freq_hz : -t->max_freq_hz;
        }
        p.ppm = rnd_range(-t->max_ppm, t->max_ppm);
        len = (size_t)(p.start + (double)t->nbits * SYM_SAMPLES + 200.0);
        ch.noise_sigma = (t->ebn0_db >= 100.0) ? 0.0 : sigma_for(t->amp, t->ebn0_db);
        render(&p, 1, &ch, words, len);
        count = phy_run(words, len);
        b = find_pkt(&p, count);
        if (b != NULL) {
            double se = fabs((double)b->start_sample - p.start);
            double fe = fabs((double)b->freq_offset_hz - p.freq_hz);
            /* a clipped carrier cannot read more than full scale */
            double a = (t->amp > 511.0) ? 511.0 : t->amp;
            double pe = fabs(10.0 * log10((double)b->power / (a * a)));

            r.good++;
            if (se > r.max_start_err) {
                r.max_start_err = se;
            }
            if (fe > r.max_freq_err) {
                r.max_freq_err = fe;
            }
            if (pe > r.max_power_db) {
                r.max_power_db = pe;
            }
            if (b->sync_errors > DECT_PHY_SYNC_ERRORS_DEFAULT) {
                r.bad_sync_count++;
            }
        }
        {
            /* One report at the packet's place is the packet, right or wrong; all others are extra. */
            int seen = 0;
            /* A report of noise alone reads about an eighth of the noise in the 16 MHz capture. */
            double floor_power = ch.noise_sigma * ch.noise_sigma / 2.0;
            uint8_t a[8];
            int j;

            pkt_afield(&p, a);
            for (k = 0; k < count; k++) {
                if (out[k].carrier == p.carrier &&
                    fabs((double)out[k].start_sample - p.start) < 100.0 && !seen) {
                    seen = 1;
                    continue;
                }
                r.extras++;
                if ((double)out[k].power > floor_power &&
                    (b == NULL || out[k].power > b->power / 100u)) {
                    r.loud_extras++;
                }
                for (j = 0; j < 8 && out[k].afield[j] == (uint8_t)~a[j]; j++) {
                }
                r.mirrors += (j == 8);
            }
        }
    }
    return r;
}

static trial_t trial_default(void)
{
    trial_t t;

    memset(&t, 0, sizeof t);
    t.ebn0_db = 20.0;
    t.amp = 100.0;
    t.max_freq_hz = 100000.0;
    t.max_ppm = 35.0;
    t.nbits = P32_BITS;
    t.trials = 500;
    return t;
}

static void print_result(const char *name, const trial_t *t, const result_t *r)
{
    printf("%s: %u/%u (%.2f %%), extras %u (loud %u, inverted copies %u), worst start %.2f samples, offset %.0f Hz, "
           "power %.2f dB\n",
           name, (unsigned)r->good, (unsigned)t->trials, 100.0 * r->good / t->trials, (unsigned)r->extras,
           (unsigned)r->loud_extras, (unsigned)r->mirrors,
           r->max_start_err, r->max_freq_err, r->max_power_db);
}

/* ---- gates ------------------------------------------------------------------------------- */

static void gate_p1_p2_p7(void)
{
    trial_t t = trial_default();
    result_t r;

    t.ebn0_db = 17.0;
    r = run_trials(&t);
    print_result("P1 17 dB", &t, &r);
    CHECK(r.good >= t.trials * 90u / 100u, "P1: %u of %u", r.good, t.trials);
    /* noise alone gives a report now and then (gate P3); anything louder is a fault */
    CHECK(r.loud_extras == 0u && r.extras <= 5u, "P1: %u reports besides the packet", r.extras);

    t.ebn0_db = 20.0;
    r = run_trials(&t);
    print_result("P2 20 dB", &t, &r);
    CHECK(r.good >= t.trials * 99u / 100u, "P2: %u of %u", r.good, t.trials);
    CHECK(r.loud_extras == 0u && r.extras <= 5u, "P2: %u reports besides the packet (B field or ghost)",
          r.extras);
    CHECK(r.max_start_err <= 8.0, "P7 start: %.2f samples", r.max_start_err);
    CHECK(r.max_freq_err <= 20000.0, "P7 offset: %.0f Hz", r.max_freq_err);
    CHECK(r.max_power_db <= 2.0, "P7 power: %.2f dB", r.max_power_db);
}

static void gate_p3(void)
{
    const channel_t ch = { 40.0, 0.0, 0.0, 0.0, 0.0 };
    uint32_t span;
    uint32_t reports = 0;
    uint32_t good = 0;

    for (span = 0; span < 50u; span++) {
        size_t count;
        size_t k;

        render(NULL, 0, &ch, words, CAP_MAX);
        count = phy_run(words, CAP_MAX);
        reports += (uint32_t)count;
        for (k = 0; k < count; k++) {
            good += (uint32_t)crc_good(out[k].afield);
        }
    }
    printf("P3 noise only, 50 spans: %u reports, %u CRC-good\n", reports, good);
    CHECK(good == 0u, "P3: %u CRC-good reports on noise", good);
    CHECK(reports <= 5u, "P3: %u reports on noise", reports);
}

static void gate_p4(void)
{
    trial_t t = trial_default();
    result_t r;

    t.ebn0_db = 1000.0;
    t.amp = 700.0;
    r = run_trials(&t);
    print_result("P4 clipped", &t, &r);
    CHECK(r.good >= t.trials * 99u / 100u, "P4: %u of %u", r.good, t.trials);
    CHECK(r.loud_extras == 0u, "P4: %u ghosts less than 20 dB down", r.loud_extras);
    /* An inverted copy would make dect_tracker think the I/Q spectrum is inverted. */
    CHECK(r.mirrors == 0u, "P4: %u inverted copies", r.mirrors);
}

/* Two packets at once on neighbouring carriers; `second_db` is the level of the second. */
static void neighbours(const char *name, double second_db, int gate_first, int gate_second)
{
    enum { TRIALS = 200 };
    uint32_t good0 = 0;
    uint32_t good1 = 0;
    uint32_t loud = 0;
    uint32_t n;

    for (n = 0; n < TRIALS; n++) {
        static pkt_t p[2];
        channel_t ch = { 0.0, 0.0, 0.0, 0.0, 0.0 };
        uint32_t low = rnd32() % (DECT_CARRIERS - 1u);
        uint32_t flip = rnd32() & 1u;
        const dect_burst_t *b0;
        const dect_burst_t *b1;
        size_t len;
        size_t count;
        size_t k;
        int j;

        pkt_random(&p[0], low + flip, rnd32() & 1u, P32_BITS);
        pkt_random(&p[1], low + 1u - flip, rnd32() & 1u, P32_BITS);
        p[1].amp = 100.0 * pow(10.0, second_db / 20.0);
        for (j = 0; j < 2; j++) {
            p[j].start = rnd_range(64.0, 400.0);
            p[j].freq_hz = rnd_range(-100000.0, 100000.0);
            p[j].ppm = rnd_range(-35.0, 35.0);
        }
        len = (size_t)(400.0 + P32_BITS * SYM_SAMPLES + 200.0);
        ch.noise_sigma = sigma_for(100.0, 20.0); /* 20 dB on the first, the weak one */
        render(p, 2, &ch, words, len);
        count = phy_run(words, len);
        b0 = find_pkt(&p[0], count);
        b1 = find_pkt(&p[1], count);
        good0 += (b0 != NULL);
        good1 += (b1 != NULL);
        for (k = 0; k < count; k++) {
            int own = 0;

            /* A report at a packet's own carrier and time is that packet, even with wrong bits. */
            for (j = 0; j < 2; j++) {
                own |= out[k].carrier == p[j].carrier &&
                       fabs((double)out[k].start_sample - p[j].start) < 100.0;
            }
            if (!own) {
                loud += (out[k].power > (uint32_t)(p[1].amp * p[1].amp / 100.0));
            }
        }
    }
    printf("%s: first %u/%u, second %u/%u, ghosts less than 20 dB down %u\n", name, good0,
           (unsigned)TRIALS, good1, (unsigned)TRIALS, loud);
    CHECK((int)good0 >= TRIALS * gate_first / 100, "%s first: %u", name, good0);
    CHECK((int)good1 >= TRIALS * gate_second / 100, "%s second: %u", name, good1);
    CHECK(loud == 0u, "%s: %u ghosts", name, loud);
}

static void gate_p5(void)
{
    /* "both decoded" is read as at least 99 % each; "weak at least 90 %". */
    neighbours("P5 equal neighbours", 0.0, 99, 99);
    neighbours("P5 neighbour +15 dB", 15.0, 90, 90);
}

static void gate_p6(void)
{
    trial_t t = trial_default();
    result_t r;

    t.ch.dc_i = 40.0;
    t.ch.dc_q = -40.0;
    t.ch.iq_gain_db = 1.0;
    t.ch.iq_phase_deg = 5.0;
    r = run_trials(&t);
    print_result("P6 DC + I/Q error", &t, &r);
    CHECK(r.good >= t.trials * 99u / 100u, "P6: %u of %u", r.good, t.trials);
    CHECK(r.loud_extras == 0u, "P6: %u ghosts less than 20 dB down", r.loud_extras);
}

/*
 * LO leakage as large as the signal, or larger, on the two carriers next to the LO (indices 1 and 2,
 * +-864 kHz), where the channel filter rejects DC by only about 10 dB.
 */
static void gate_dc_weak(void)
{
    static const double amp[] = { 40.0, 20.0 };
    enum { TRIALS = 100 };
    size_t a;
    uint32_t c;

    for (a = 0; a < sizeof amp / sizeof amp[0]; a++) {
        for (c = 1u; c <= 2u; c++) {
            channel_t ch = { 0.0, 40.0, -40.0, 0.0, 0.0 };
            uint32_t good = 0;
            uint32_t n;

            ch.noise_sigma = sigma_for(amp[a], 20.0);
            for (n = 0; n < TRIALS; n++) {
                static pkt_t p;
                size_t count;

                pkt_random(&p, c, rnd32() & 1u, P32_BITS);
                p.amp = amp[a];
                p.start = rnd_range(64.0, 700.0);
                p.freq_hz = rnd_range(-100000.0, 100000.0);
                p.ppm = rnd_range(-35.0, 35.0);
                render(&p, 1, &ch, words, 7000);
                count = phy_run(words, 7000);
                good += (find_pkt(&p, count) != NULL);
            }
            printf("DC (40,-40), amplitude %.0f, carrier %u: %u/%u\n", amp[a], (unsigned)c, good,
                   (unsigned)TRIALS);
            CHECK(good >= TRIALS * 99u / 100u, "DC at amplitude %.0f carrier %u: %u of %u", amp[a],
                  (unsigned)c, good, (unsigned)TRIALS);
        }
    }
}

/* Random B bits and an A field with a random header and tail and a good R-CRC. */
static void pkt_valid(pkt_t *p, uint32_t carrier, uint32_t dir)
{
    uint8_t a[8];
    uint16_t crc;
    uint32_t k;

    pkt_random(p, carrier, dir, P32_BITS);
    for (k = 0; k < 6u; k++) {
        a[k] = (uint8_t)rnd32();
    }
    crc = spec_rcrc(a, 6);
    a[6] = (uint8_t)(crc >> 8);
    a[7] = (uint8_t)crc;
    for (k = 0; k < 64u; k++) {
        p->bits[32u + k] = (uint8_t)((a[k / 8u] >> (7u - (k % 8u))) & 1u);
    }
}

typedef struct {
    double gain_db;
    double phase_deg;
    double amp;
    uint32_t carrier_first; /* the carrier is drawn from carrier_first .. carrier_first + carriers - 1 */
    uint32_t carriers;
    int swapped;            /* non-zero: I and Q exchanged, a real wiring or driver fault */
} image_row_t;

/* 100 base packets through phy and tracker; returns the tracker's inverted-spectrum count. */
static uint32_t image_run(const image_row_t *row, uint32_t *decoded)
{
    static dect_tracker_t tracker;
    dect_tracker_stats_t stats;
    channel_t ch = { 2.0, 0.0, 0.0, 0.0, 0.0 };
    uint32_t n;

    ch.iq_gain_db = row->gain_db;
    ch.iq_phase_deg = row->phase_deg;
    *decoded = 0u;
    CHECK(dect_tracker_init(&tracker) == DECT_OK, "tracker init");
    for (n = 0; n < 100u; n++) {
        static pkt_t p;
        static dect_obs_t obs[OUT_MAX];
        size_t count;
        size_t k;

        pkt_valid(&p, row->carrier_first + rnd32() % row->carriers, DECT_DIR_FP);
        p.amp = row->amp;
        p.start = rnd_range(64.0, 700.0);
        p.freq_hz = rnd_range(-50000.0, 50000.0);
        render(&p, 1, &ch, words, 7000);
        if (row->swapped != 0) {
            for (k = 0; k < 7000u; k++) {
                words[k] = dect_iq_pack(dect_iq_q(words[k]), dect_iq_i(words[k]));
            }
        }
        count = phy_run(words, 7000);
        *decoded += (find_pkt(&p, count) != NULL);
        for (k = 0; k < count; k++) {
            memset(&obs[k], 0, sizeof obs[k]);
            obs[k].time_ticks = (uint64_t)n * DECT_FRAME_TICKS + (uint64_t)(out[k].start_sample + 1000);
            obs[k].power = out[k].power;
            obs[k].carrier = out[k].carrier;
            obs[k].direction = out[k].direction;
            memcpy(obs[k].afield, out[k].afield, 8);
        }
        CHECK(dect_tracker_add(&tracker, obs, count) == DECT_OK, "tracker add");
    }
    CHECK(dect_tracker_stats(&tracker, &stats) == DECT_OK, "tracker stats");
    return stats.inverted_spectrum;
}

/* A correct receiver with poor image rejection, or one that clips, must not look like swapped I and Q. */
static void gate_images(void)
{
    static const double iq[][2] = { { 1.0, 5.0 }, { 2.0, 5.0 }, { 1.0, 10.0 }, { 3.0, 10.0 } };
    static const double amp[] = { 60.0, 200.0, 450.0 };
    static const double clipped[] = { 900.0, 2000.0 };
    image_row_t row;
    uint32_t decoded;
    uint32_t inverted;
    size_t i;
    size_t a;
    uint32_t c;

    for (i = 0; i < sizeof iq / sizeof iq[0]; i++) {
        for (a = 0; a < sizeof amp / sizeof amp[0]; a++) {
            memset(&row, 0, sizeof row);
            row.gain_db = iq[i][0];
            row.phase_deg = iq[i][1];
            row.amp = amp[a];
            row.carriers = 4u; /* indices 0..3 have their mirror among the carriers */
            inverted = image_run(&row, &decoded);
            printf("image %.0f dB/%.0f deg amp %.0f: decoded %u/100, inverted_spectrum %u\n", row.gain_db,
                   row.phase_deg, row.amp, decoded, inverted);
            CHECK(decoded >= 99u, "image row: %u of 100 decoded", decoded);
            CHECK(inverted == 0u, "image %.0f dB/%.0f deg amp %.0f: inverted_spectrum %u", row.gain_db,
                  row.phase_deg, row.amp, inverted);
        }
    }
    for (a = 0; a < sizeof clipped / sizeof clipped[0]; a++) {
        for (c = 1u; c <= 2u; c++) {
            memset(&row, 0, sizeof row);
            row.amp = clipped[a];
            row.carrier_first = c;
            row.carriers = 1u;
            inverted = image_run(&row, &decoded);
            printf("clipped amp %.0f carrier %u: decoded %u/100, inverted_spectrum %u\n", row.amp,
                   (unsigned)c, decoded, inverted);
            CHECK(decoded >= 99u, "clipped row: %u of 100 decoded", decoded);
            CHECK(inverted == 0u, "clipped amp %.0f carrier %u: inverted_spectrum %u", row.amp, (unsigned)c,
                  inverted);
        }
    }
    /* The counter must still work: exchanged I and Q, with an image as well, is reported every time. */
    for (i = 0; i < 2; i++) {
        memset(&row, 0, sizeof row);
        row.gain_db = (i == 0) ? 0.0 : 2.0;
        row.phase_deg = (i == 0) ? 0.0 : 5.0;
        row.amp = 200.0;
        row.carriers = 4u;
        row.swapped = 1;
        inverted = image_run(&row, &decoded);
        printf("I and Q exchanged, %.0f dB/%.0f deg: inverted_spectrum %u/100\n", row.gain_db, row.phase_deg,
               inverted);
        CHECK(inverted >= 99u, "swapped I and Q not reported: %u of 100", inverted);
    }
}

/* A span with two packets on each carrier, one straddling every split point below. */
static size_t make_busy_span(uint32_t *w)
{
    static pkt_t p[2 * DECT_CARRIERS];
    channel_t ch = { 0.0, 0.0, 0.0, 0.0, 0.0 };
    uint32_t k;

    ch.noise_sigma = sigma_for(60.0, 20.0);
    for (k = 0; k < 2u * DECT_CARRIERS; k++) {
        pkt_random(&p[k], k % DECT_CARRIERS, k & 1u, P32_BITS);
        p[k].amp = 60.0;
        p[k].start = 200.0 + 4300.0 * k + rnd_unit();
        p[k].freq_hz = rnd_range(-50000.0, 50000.0);
    }
    render(p, 2u * DECT_CARRIERS, &ch, w, CAP_MAX);
    return CAP_MAX;
}

static int same_burst(const dect_burst_t *a, const dect_burst_t *b)
{
    return a->start_sample == b->start_sample && a->freq_offset_hz == b->freq_offset_hz &&
           a->power == b->power && a->carrier == b->carrier && a->direction == b->direction &&
           a->sync_errors == b->sync_errors && memcmp(a->afield, b->afield, 8) == 0;
}

static void gate_p8(void)
{
    static dect_burst_t whole[OUT_MAX];
    static uint32_t part[5][20000];
    const uint32_t cuts[6] = { 0u, 700u, 701u, 15360u, 30720u + 13u, CAP_MAX };
    dect_capture_t cap;
    size_t n_whole;
    size_t count = 0;
    size_t k;
    uint32_t s;

    make_busy_span(words);
    n_whole = phy_run(words, CAP_MAX);
    CHECK(n_whole == 2u * DECT_CARRIERS, "P8 whole span: %u packets", (unsigned)n_whole);
    memcpy(whole, out, sizeof whole);

    memset(&cap, 0, sizeof cap);
    cap.segs = 5;
    for (s = 0; s < 5u; s++) {
        cap.seg[s].count = cuts[s + 1u] - cuts[s];
        memcpy(part[s], words + cuts[s], cap.seg[s].count * sizeof(uint32_t));
        cap.seg[s].words = part[s];
    }
    CHECK(dect_phy_process(&phy, &cap, out, OUT_MAX, &count) == DECT_OK, "P8 segmented call");
    CHECK(count == n_whole, "P8: %u against %u packets", (unsigned)count, (unsigned)n_whole);
    for (k = 0; k < count && k < n_whole; k++) {
        CHECK(same_burst(&out[k], &whole[k]), "P8: result %u differs", (unsigned)k);
    }
    /* grouped by carrier, ascending in start within a carrier */
    for (k = 1; k < n_whole; k++) {
        CHECK(whole[k].carrier > whole[k - 1u].carrier ||
                  (whole[k].carrier == whole[k - 1u].carrier &&
                   whole[k].start_sample > whole[k - 1u].start_sample),
              "result order at %u", (unsigned)k);
    }
    printf("P8 five segments: %u packets, compared with one segment\n", (unsigned)count);
}

static void gate_p9(void)
{
    /* The A field ends 96 symbols = 1333.3 samples after p0. */
    const channel_t clean = { 0.0, 0.0, 0.0, 0.0, 0.0 };
    uint32_t trials = 0;
    uint32_t good = 0;
    uint32_t n;

    for (n = 0; n < 400u; n++) {
        static pkt_t p;
        const uint32_t nbits = (n & 1u) ? P00_BITS : P32_BITS;
        channel_t ch = clean;
        size_t len;
        size_t count;

        pkt_random(&p, n % DECT_CARRIERS, (n / 2u) & 1u, nbits);
        p.start = 64.0 + ((n < 40u) ? 0.0 : rnd_range(0.0, 40.0));
        p.freq_hz = rnd_range(-100000.0, 100000.0);
        len = (size_t)ceil(p.start + 96.0 * SYM_SAMPLES) + 64u;
        ch.noise_sigma = (n % 4u < 2u) ? 0.0 : sigma_for(100.0, 20.0);
        render(&p, 1, &ch, words, len);
        count = phy_run(words, len);
        trials++;
        good += (find_pkt(&p, count) != NULL);
    }
    printf("P9 64-sample margins: %u/%u\n", good, trials);
    CHECK(good >= trials * 99u / 100u, "P9: %u of %u", good, trials);
}

/* ---- contract ---------------------------------------------------------------------------- */

static void contract_tests(void)
{
    static pkt_t p;
    const channel_t ch = { 0.0, 0.0, 0.0, 0.0, 0.0 };
    static dect_phy_t fresh;
    dect_phy_config_t cfg = { 0x1F, 2 };
    dect_capture_t cap;
    dect_burst_t one[2];
    uint8_t untouched[sizeof one];
    size_t count = 77;
    size_t len;
    size_t n;

    CHECK(dect_phy_init(NULL, &cfg) == DECT_E_ARG, "init NULL phy");
    CHECK(dect_phy_init(&phy, NULL) == DECT_E_ARG, "init NULL config");
    cfg.carrier_mask = 0;
    CHECK(dect_phy_init(&phy, &cfg) == DECT_E_ARG, "mask 0");
    cfg.carrier_mask = 0x20;
    CHECK(dect_phy_init(&phy, &cfg) == DECT_E_ARG, "mask 0x20");
    cfg.carrier_mask = 1;
    cfg.max_sync_errors = 5;
    CHECK(dect_phy_init(&phy, &cfg) == DECT_E_ARG, "5 sync errors");

    memset(words, 0, 1000 * sizeof words[0]);
    memset(&cap, 0, sizeof cap);
    cap.seg[0].words = words;
    cap.seg[0].count = 1000;
    cap.segs = 1;
    CHECK(dect_phy_process(&fresh, &cap, one, 2, &count) == DECT_E_STATE, "not initialised");

    phy_setup(0x1F, 2);
    CHECK(dect_phy_process(NULL, &cap, one, 2, &count) == DECT_E_ARG, "NULL phy");
    CHECK(dect_phy_process(&phy, NULL, one, 2, &count) == DECT_E_ARG, "NULL capture");
    CHECK(dect_phy_process(&phy, &cap, NULL, 2, &count) == DECT_E_ARG, "NULL bursts");
    CHECK(dect_phy_process(&phy, &cap, one, 0, &count) == DECT_E_ARG, "capacity 0");
    CHECK(dect_phy_process(&phy, &cap, one, 2, NULL) == DECT_E_ARG, "NULL count");
    cap.segs = 0;
    CHECK(dect_phy_process(&phy, &cap, one, 2, &count) == DECT_E_ARG, "0 segments");
    cap.segs = 6;
    CHECK(dect_phy_process(&phy, &cap, one, 2, &count) == DECT_E_ARG, "6 segments");
    cap.segs = 2;
    CHECK(dect_phy_process(&phy, &cap, one, 2, &count) == DECT_E_ARG, "NULL words");
    cap.seg[1].words = words;
    CHECK(dect_phy_process(&phy, &cap, one, 2, &count) == DECT_E_ARG, "count 0");
    cap.seg[1].count = DECT_CAPTURE_SAMPLES_MAX;
    CHECK(dect_phy_process(&phy, &cap, one, 2, &count) == DECT_E_ARG, "too long");
    cap.seg[1].count = 0xFFFFFFFFu;
    CHECK(dect_phy_process(&phy, &cap, one, 2, &count) == DECT_E_ARG, "sum overflows");
    CHECK(count == 77u, "count written on DECT_E_ARG");

    cap.segs = 1;
    cap.seg[0].count = 1;
    CHECK(dect_phy_process(&phy, &cap, one, 2, &count) == DECT_OK && count == 0u, "one sample");
    cap.seg[0].count = 1000;
    CHECK(dect_phy_process(&phy, &cap, one, 2, &count) == DECT_OK && count == 0u, "all zero");

    /* three packets, room for two: the first two, DECT_E_FULL; disabled carriers report nothing */
    {
        static pkt_t three[3];
        uint32_t k;

        for (k = 0; k < 3u; k++) {
            pkt_random(&three[k], 2, DECT_DIR_FP, P32_BITS);
            three[k].start = 100.0 + 6666.0 * k;
        }
        render(three, 3, &ch, words, 20100);
        cap.seg[0].count = 20100;
        memset(one, 0xA5, sizeof one);
        CHECK(dect_phy_process(&phy, &cap, one, 2, &count) == DECT_E_FULL && count == 2u,
              "full: count %u", (unsigned)count);
        CHECK(abs(one[0].start_sample - 100) <= 8 && abs(one[1].start_sample - 6766) <= 8,
              "full keeps the first results: %d, %d", one[0].start_sample, one[1].start_sample);

        phy_setup((uint8_t)(0x1Fu & ~(1u << 2)), 2);
        memset(one, 0xA5, sizeof one);
        memset(untouched, 0xA5, sizeof untouched);
        CHECK(dect_phy_process(&phy, &cap, one, 2, &count) == DECT_OK && count == 0u,
              "carrier 2 disabled: %u reports", (unsigned)count);
        CHECK(memcmp(one, untouched, sizeof one) == 0, "output written without a report");
    }

    /* a packet that starts too late for a63 to be inside is not reported */
    phy_setup(0x1F, 2);
    pkt_random(&p, 1, DECT_DIR_PP, P32_BITS);
    p.start = 200.0;
    render(&p, 1, &ch, words, 2000);
    len = (size_t)(p.start + 96.0 * SYM_SAMPLES);
    for (n = len - 200u; n <= len - 10u; n += 10u) {
        CHECK(phy_run(words, n) == 0u, "reported with the A field cut at %u of %u", (unsigned)n,
              (unsigned)len);
    }
    CHECK(phy_run(words, len + 10u) == 1u, "packet ending 10 samples before the end");

    /* a zero-error match is required when max_sync_errors is 0; one wrong sync bit is then missed */
    pkt_random(&p, 0, DECT_DIR_FP, P32_BITS);
    p.bits[20] ^= 1u;
    p.start = 200.0;
    render(&p, 1, &ch, words, 7000);
    phy_setup(0x01, 0);
    CHECK(phy_run(words, 7000) == 0u, "one sync error accepted at limit 0");
    phy_setup(0x01, 1);
    CHECK(phy_run(words, 7000) == 1u && out[0].sync_errors == 1u, "one sync error at limit 1");
}

/* The second match on one carrier: its own B field, the next slot, a collision. */
static void same_carrier_tests(void)
{
    static pkt_t p[2];
    channel_t ch = { 0.0, 0.0, 0.0, 0.0, 0.0 };
    const size_t len = 16000;
    uint32_t k;
    size_t count;

    ch.noise_sigma = sigma_for(100.0, 20.0);
    phy_setup(0x04, 2);

    /* an S field inside the B field must not make the bits after it come out */
    pkt_random(&p[0], 2, DECT_DIR_FP, P32_BITS);
    for (k = 0; k < 32u; k++) {
        p[0].bits[150u + k] = (uint8_t)((S_FP >> (31u - k)) & 1u);
    }
    p[0].start = 200.0;
    render(p, 1, &ch, words, len);
    count = phy_run(words, len);
    CHECK(count == 1u && find_pkt(&p[0], count) != NULL, "S pattern in B field: %u reports",
          (unsigned)count);

    /* a much weaker packet in the next slot (480 symbols on) is a packet */
    pkt_random(&p[0], 2, DECT_DIR_FP, P32_BITS);
    pkt_random(&p[1], 2, DECT_DIR_PP, P32_BITS);
    p[0].start = 200.0;
    p[0].amp = 300.0;
    p[1].start = 200.0 + 480.0 * SYM_SAMPLES;
    p[1].amp = 60.0;
    ch.noise_sigma = sigma_for(60.0, 20.0);
    render(p, 2, &ch, words, len);
    count = phy_run(words, len);
    CHECK(count == 2u && find_pkt(&p[0], count) != NULL && find_pkt(&p[1], count) != NULL,
          "weak packet in the next slot: %u reports", (unsigned)count);

    /* a much stronger packet that starts inside a weak one is still found */
    p[0].amp = 30.0;
    p[1].amp = 300.0;
    p[1].start = 200.0 + 200.0 * SYM_SAMPLES;
    ch.noise_sigma = sigma_for(30.0, 20.0);
    render(p, 2, &ch, words, len);
    count = phy_run(words, len);
    CHECK(find_pkt(&p[1], count) != NULL, "stronger colliding packet missed");
}

/* ---- measurements ------------------------------------------------------------------------ */

static void sensitivity_sweep(void)
{
    static const double ebn0[] = { 11.0, 12.0, 14.0, 16.0, 17.0, 18.0, 20.0 };
    static const double offset[] = { 0.0, 100000.0, 150000.0, 200000.0 };
    size_t i;
    size_t j;

    printf("sensitivity (simulated): %% of packets with all 64 A bits right, 600 per point\n");
    printf("  Eb/N0 dB :");
    for (j = 0; j < sizeof ebn0 / sizeof ebn0[0]; j++) {
        printf("%7.0f", ebn0[j]);
    }
    printf("\n");
    for (i = 0; i < sizeof offset / sizeof offset[0]; i++) {
        printf("  +-%3.0f kHz:", offset[i] / 1000.0);
        for (j = 0; j < sizeof ebn0 / sizeof ebn0[0]; j++) {
            trial_t t = trial_default();
            result_t r;

            t.ebn0_db = ebn0[j];
            t.max_freq_hz = -offset[i];
            t.nbits = P00_BITS;
            t.trials = 600;
            r = run_trials(&t);
            printf("%7.1f", 100.0 * r.good / t.trials);
            fflush(stdout);
        }
        printf("\n");
    }
}

/*
 * Work per capture, counted from the algorithm's structure; the cycles per operation are guesses
 * for plain C on the S3, not measurements. The host time is measured.
 */
static void cost_report(void)
{
    const double n = DECT_SPAN_SAMPLES;
    const double carriers = DECT_CARRIERS;
    const double v = n / 2.0;            /* after the decimator, 8 MS/s */
    const double m = n * 36.0 / 125.0;   /* resampler outputs, 4.608 MS/s */
    const double mix = n * 20.0;         /* unpack, 4 multiplies, phasor lookup, stores */
    const double dec = v * 2.0 * 8.0;    /* 4-tap decimator, two rails */
    const double fir = m * 2.0 * 24.0 * 3.0; /* 24 taps x 2 rails x 3 cycles a MAC */
    const double demod = m * 80.0;       /* cross product, divide, table, post filter, rings */
    const double search = m * 70.0;      /* sync word sliced until it cannot match: ~6 symbols */
    const double total = carriers * (mix + dec + fir + demod + search);
    clock_t t0;
    uint32_t k;

    printf("estimated S3 cycles per %u-sample capture, %u carriers (assumed costs, not measured):\n",
           (unsigned)DECT_SPAN_SAMPLES, (unsigned)DECT_CARRIERS);
    printf("  mix %.1f M, decimate %.1f M, FIR %.1f M, discriminator %.1f M, search %.1f M\n",
           carriers * mix / 1e6, carriers * dec / 1e6, carriers * fir / 1e6,
           carriers * demod / 1e6, carriers * search / 1e6);
    printf("  total %.1f M = %.0f ms at 240 MHz\n", total / 1e6, total / 240000.0);

    make_busy_span(words);
    phy_setup(0x1F, 2);
    t0 = clock();
    for (k = 0; k < 100u; k++) {
        (void)phy_run(words, CAP_MAX);
    }
    printf("host: %.2f ms per capture (measured, this build, this machine)\n",
           1000.0 * (double)(clock() - t0) / CLOCKS_PER_SEC / 100.0);
}

int main(void)
{
    const uint8_t crc_example[6] = { 0x6E, 0x00, 0x4E, 0xB4, 0xBD, 0x50 };

    CHECK(spec_rcrc(crc_example, 6) == 0x8A9E, "test's own R-CRC disagrees with the worked example");
    printf("sizeof(dect_phy_t) = %u\n", (unsigned)sizeof(dect_phy_t));

    contract_tests();
    same_carrier_tests();
    phy_setup(0x1F, DECT_PHY_SYNC_ERRORS_DEFAULT);
    gate_p1_p2_p7();
    gate_p3();
    gate_p4();
    gate_p5();
    gate_p6();
    gate_dc_weak();
    gate_images();
    gate_p8();
    gate_p9();
    sensitivity_sweep();
    cost_report();

    printf("%d failure(s)\n", failures);
    return failures != 0;
}
