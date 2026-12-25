/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * DECT air generator (host only). Protocol facts are taken from
 *   P2: ETSI EN 300 175-2 V2.9.1, physical layer
 *       https://www.etsi.org/deliver/etsi_en/300100_300199/30017502/02.09.01_60/en_30017502v020901p.pdf
 *   P3: ETSI EN 300 175-3 V2.9.1, MAC layer
 *       https://www.etsi.org/deliver/etsi_en/300100_300199/30017503/02.09.01_60/en_30017503v020901p.pdf
 * and from no receiver code.
 *
 * Model. The signal is computed in closed form from absolute time, never accumulated sample by
 * sample, so a sample has the same value whichever window asks for it. Noise and random bits are
 * hashes of (seed, position) for the same reason.
 *
 * Choices the specification leaves open (assumptions, not measurements):
 *  - attack: raised cosine over 2 us before the first bit, on an unmodulated carrier (P2 4.9 allows
 *    this; P2 5.2.1 allows up to 10 us);
 *  - release: full level for 0.5 us after the last bit (P2 5.2.5), then raised cosine over 2 us;
 *  - fading runs from the centre of the first bit sent to the centre of the last, flat outside;
 *  - impairment order: noise, then I/Q error, then DC (so dc_i and dc_q appear unaltered in the
 *    words), then the I/Q swap, then rounding and clipping.
 *
 * Beyond the header's list, DECT_E_ARG is also returned for non-finite numbers, negative
 * noise_sigma or echo_gain, and values outside the limits checked in burst_ok() and render().
 */
#include <math.h>
#include <string.h>

#include "dect_synth.h"

#define SYNTH_PI 3.14159265358979323846

/* P2 4.6 and annex C: field lengths in bits. */
#define PROLONG_BITS 16u
#define S_BITS 32u
#define HEADER_BITS 8u
#define TAIL_BYTES 5u
#define CRC_BITS 16u
#define B_BITS 320u
#define X_BITS 4u
#define Z_BITS 4u

/* P2 4.6: s0..s31 with s0 in bit 31. */
#define S_FIELD_FP 0xAAAAE98Au
#define S_FIELD_PP 0x55551675u

/* P3 6.2.5.2: x^16 + x^10 + x^8 + x^7 + x^3 + 1, and the last check bit inverted. */
#define RCRC_POLY 0x0589u
#define RCRC_FINAL_INVERT 0x0001u
#define RCRC_CORRUPT_MASK 0x5A5Au

/* P2 5.4: GFSK, BT 0.5, "1" is +288 kHz. */
#define DEVIATION_HZ 288000.0
#define BT 0.5
/* Symbols either side of the current one over which the Gaussian pulse is not yet 0 or 1. */
#define PULSE_REACH 4

#define ATTACK_SAMPLES 32.0 /* 2 us */
#define HOLD_SAMPLES 8.0    /* 0.5 us */
#define RELEASE_SAMPLES 32.0

#define CHUNK_SAMPLES 512u

#define TIME_LIMIT 1.0e15 /* ticks; still exact to 1/8 of a sample in a double */
#define DELAY_LIMIT 1.0e6
#define PPM_LIMIT 5.0e5
#define FADE_LIMIT_DB 200.0

/* Domains keep the hashed random streams apart. */
#define DOMAIN_DATA 0x44415441u
#define DOMAIN_NOISE 0x4E4F4953u
#define DOMAIN_JUNK 0x4A554E4Bu

typedef struct {
    double re;
    double im;
} synth_iq_t;

/* One packet, prepared for evaluation at any time. */
typedef struct {
    uint8_t bits[DECT_SYNTH_BITS_MAX];
    int32_t sum[DECT_SYNTH_BITS_MAX + 1u]; /* sum[k] = bits before k, counted as +1 or -1 */
    uint32_t nbits;
    double symbol;      /* samples per symbol */
    double sigma;       /* Gaussian filter width, in symbols */
    double first;       /* time the first bit sent begins */
    double end;         /* time the last bit ends */
    double p0;          /* time p0 begins */
    double p0_symbols;  /* p0, in symbols after `first` */
    double p0_mod;      /* modulation integral at p0 */
    double carrier_rad; /* carrier advance per sample */
    double mod_rad;     /* phase per unit of modulation integral */
} synth_packet_t;

/* splitmix64 finaliser: a fixed mixing of all 64 bits. */
static uint64_t mix64(uint64_t x)
{
    x ^= x >> 30;
    x *= 0xBF58476D1CE4E5B9ull;
    x ^= x >> 27;
    x *= 0x94D049BB133111EBull;
    x ^= x >> 31;
    return x;
}

static uint64_t hash_at(uint32_t domain, uint32_t seed, uint64_t index)
{
    uint64_t key = mix64(((uint64_t)domain << 32) | seed);

    return mix64(key + (index + 1u) * 0x9E3779B97F4A7C15ull);
}

static int burst_ok(const dect_synth_burst_t *b)
{
    if (b->carrier >= DECT_CARRIERS ||
        (b->direction != (uint8_t)DECT_DIR_FP && b->direction != (uint8_t)DECT_DIR_PP)) {
        return 0;
    }
    if (!isfinite(b->start_sample) || !isfinite(b->freq_offset_hz) || !isfinite(b->clock_ppm) ||
        !isfinite(b->amplitude) || !isfinite(b->phase_rad) || !isfinite(b->fade_db) ||
        !isfinite(b->echo_gain) || !isfinite(b->echo_delay_samples) ||
        !isfinite(b->echo_phase_rad)) {
        return 0;
    }
    return b->amplitude >= 0.0 && b->echo_gain >= 0.0 && fabs(b->start_sample) <= TIME_LIMIT &&
           fabs(b->echo_delay_samples) <= DELAY_LIMIT && fabs(b->clock_ppm) <= PPM_LIMIT &&
           fabs(b->fade_db) <= FADE_LIMIT_DB;
}

static int channel_ok(const dect_synth_channel_t *c)
{
    return isfinite(c->noise_sigma) && c->noise_sigma >= 0.0 && isfinite(c->dc_i) &&
           isfinite(c->dc_q) && isfinite(c->iq_gain_imbalance_db) &&
           isfinite(c->iq_phase_error_deg);
}

/* P3 6.2.5.2: remainder of data(x) * x^16, a0 first, initial value 0. */
static uint16_t rcrc(const uint8_t *data_bits, size_t count)
{
    uint16_t reg = 0;
    size_t i;

    for (i = 0; i < count; i++) {
        uint32_t feedback = ((uint32_t)reg >> 15) ^ data_bits[i];

        reg = (uint16_t)((uint32_t)reg << 1);
        if (feedback != 0u) {
            reg ^= RCRC_POLY;
        }
    }
    return (uint16_t)(reg ^ RCRC_FINAL_INVERT);
}

/* Append `n` bits of `value`, most significant first. */
static size_t put_bits(uint8_t *bits, size_t at, uint32_t value, uint32_t n)
{
    uint32_t i;

    for (i = 0; i < n; i++) {
        bits[at + i] = (uint8_t)((value >> (n - 1u - i)) & 1u);
    }
    return at + n;
}

/* `bits` must hold DECT_SYNTH_BITS_MAX. Returns the number written. */
static size_t build_bits(const dect_synth_burst_t *b, uint8_t *bits)
{
    uint32_t s_field = (b->direction == (uint8_t)DECT_DIR_FP) ? S_FIELD_FP : S_FIELD_PP;
    size_t at = 0;
    size_t a_start;
    size_t x_start;
    uint16_t crc;
    uint32_t i;

    if (b->prolonged_preamble != 0u) {
        /* P2 annex C: the preamble pattern continued backwards, so the first 16 bits of S. */
        at = put_bits(bits, at, s_field >> 16, PROLONG_BITS);
    }
    at = put_bits(bits, at, s_field, S_BITS);

    a_start = at;
    at = put_bits(bits, at, b->header, HEADER_BITS);
    for (i = 0; i < TAIL_BYTES; i++) {
        at = put_bits(bits, at, b->tail[i], 8u);
    }
    crc = rcrc(&bits[a_start], at - a_start);
    if (b->corrupt_crc != 0u) {
        crc ^= RCRC_CORRUPT_MASK;
    }
    at = put_bits(bits, at, crc, CRC_BITS);

    /* B and X: random. A real X field is a CRC over B (P3 6.2.5.4); nothing here needs it. */
    for (i = 0; i < B_BITS + X_BITS; i++) {
        bits[at++] = (uint8_t)(hash_at(DOMAIN_DATA, b->seed, i) >> 63);
    }
    if (b->z_field != 0u) {
        /* P2 4.8: Z repeats the four X bits. */
        x_start = at - X_BITS;
        for (i = 0; i < Z_BITS; i++) {
            bits[at++] = bits[x_start + i];
        }
    }
    return at;
}

dect_status_t dect_synth_bits(const dect_synth_burst_t *burst, uint8_t *bits, size_t capacity,
                              size_t *count)
{
    uint8_t all[DECT_SYNTH_BITS_MAX];
    size_t n;

    if (burst == NULL || bits == NULL || count == NULL || !burst_ok(burst)) {
        return DECT_E_ARG;
    }
    n = build_bits(burst, all);
    if (n > capacity) {
        return DECT_E_FULL;
    }
    memcpy(bits, all, n);
    *count = n;
    return DECT_OK;
}

/*
 * Integral from minus infinity to x of the Gaussian-filtered unit step, x in symbols:
 * x * Phi(x / sigma) + sigma * phi(x / sigma).
 */
static double step_integral(double x, double sigma)
{
    double u = x / sigma;
    double cdf = 0.5 * (1.0 + erf(u / sqrt(2.0)));
    double pdf = exp(-0.5 * u * u) / sqrt(2.0 * SYNTH_PI);

    return x * cdf + sigma * pdf;
}

/*
 * Integral of the filtered data (+1 or -1 per bit, 0 outside the packet) up to x symbols after the
 * first bit begins, in symbols.
 */
static double mod_integral(const synth_packet_t *p, double x)
{
    double limit = (double)p->nbits + (double)PULSE_REACH + 1.0;
    int32_t here;
    int32_t lo;
    int32_t hi;
    int32_t k;
    double total;

    if (x < -(double)PULSE_REACH) {
        return 0.0;
    }
    if (x > limit) {
        return (double)p->sum[p->nbits];
    }
    here = (int32_t)floor(x);
    lo = here - PULSE_REACH;
    hi = here + PULSE_REACH;
    if (lo < 0) {
        lo = 0;
    } else if (lo > (int32_t)p->nbits) {
        lo = (int32_t)p->nbits;
    }
    if (hi >= (int32_t)p->nbits) {
        hi = (int32_t)p->nbits - 1;
    }
    total = (double)p->sum[lo]; /* bits long past contribute one whole symbol each */
    for (k = lo; k <= hi; k++) {
        double pulse = step_integral(x - (double)k, p->sigma) -
                       step_integral(x - (double)k - 1.0, p->sigma);

        total += (p->bits[k] != 0u) ? pulse : -pulse;
    }
    return total;
}

static void prepare(const dect_synth_burst_t *b, synth_packet_t *p)
{
    double rate = (double)DECT_SYMBOL_RATE_HZ * (1.0 + b->clock_ppm * 1.0e-6);
    double carrier_hz = (double)dect_carrier_offset_hz(b->carrier) + b->freq_offset_hz;
    uint32_t i;

    p->nbits = (uint32_t)build_bits(b, p->bits);
    p->sum[0] = 0;
    for (i = 0; i < p->nbits; i++) {
        p->sum[i + 1u] = p->sum[i] + ((p->bits[i] != 0u) ? 1 : -1);
    }
    p->symbol = (double)DECT_SAMPLE_RATE_HZ / rate;
    /* 3 dB bandwidth B = BT / T gives a Gaussian of width sqrt(ln 2) / (2 pi B). */
    p->sigma = sqrt(log(2.0)) / (2.0 * SYNTH_PI * BT);
    p->p0_symbols = (b->prolonged_preamble != 0u) ? (double)PROLONG_BITS : 0.0;
    p->p0 = b->start_sample;
    p->first = b->start_sample - p->p0_symbols * p->symbol;
    p->end = p->first + (double)p->nbits * p->symbol;
    p->carrier_rad = 2.0 * SYNTH_PI * carrier_hz / (double)DECT_SAMPLE_RATE_HZ;
    p->mod_rad = 2.0 * SYNTH_PI * DEVIATION_HZ * p->symbol / (double)DECT_SAMPLE_RATE_HZ;
    p->p0_mod = mod_integral(p, p->p0_symbols);
}

/* Power-ramp factor, 0..1. */
static double envelope(const synth_packet_t *p, double t)
{
    double attack = t - (p->first - ATTACK_SAMPLES);
    double release = t - (p->end + HOLD_SAMPLES);

    if (attack <= 0.0 || release >= RELEASE_SAMPLES) {
        return 0.0;
    }
    if (attack < ATTACK_SAMPLES) {
        return 0.5 * (1.0 - cos(SYNTH_PI * attack / ATTACK_SAMPLES));
    }
    if (release > 0.0) {
        return 0.5 * (1.0 + cos(SYNTH_PI * release / RELEASE_SAMPLES));
    }
    return 1.0;
}

/* Add one path of one packet, `delay` samples late, to the chunk starting at sample `from`. */
static void add_path(const dect_synth_burst_t *b, const synth_packet_t *p, double delay,
                     double gain, double turn, int64_t from, size_t count, synth_iq_t *acc)
{
    double lo = p->first - ATTACK_SAMPLES + delay - (double)from;
    double hi = p->end + HOLD_SAMPLES + RELEASE_SAMPLES + delay - (double)from;
    size_t n;
    size_t stop;

    if (hi <= 0.0 || lo >= (double)count) {
        return;
    }
    n = (lo > 0.0) ? (size_t)lo : 0u;
    stop = (hi < (double)count - 1.0) ? (size_t)hi + 1u : count;
    for (; n < stop; n++) {
        double t = (double)(from + (int64_t)n) - delay;
        double level = envelope(p, t);
        double x;
        double along;
        double phase;

        if (level <= 0.0) {
            continue;
        }
        x = (t - p->first) / p->symbol;
        along = (x - 0.5) / ((double)p->nbits - 1.0);
        along = (along < 0.0) ? 0.0 : ((along > 1.0) ? 1.0 : along);
        level *= gain * b->amplitude * pow(10.0, b->fade_db * along / 20.0);
        phase = b->phase_rad + turn + p->carrier_rad * (t - p->p0) +
                p->mod_rad * (mod_integral(p, x) - p->p0_mod);
        acc[n].re += level * cos(phase);
        acc[n].im += level * sin(phase);
    }
}

/* Cheap, generous test of whether a packet can reach the chunk, so that far ones are not built. */
static int may_touch(const dect_synth_burst_t *b, int64_t from, size_t count)
{
    /* No symbol is longer than 2 / nominal within PPM_LIMIT. */
    double longest = 2.0 * (double)DECT_SAMPLE_RATE_HZ / (double)DECT_SYMBOL_RATE_HZ;
    double spread = fabs(b->echo_delay_samples);
    double lo = b->start_sample - (double)PROLONG_BITS * longest - ATTACK_SAMPLES - spread;
    double hi = b->start_sample + (double)DECT_SYNTH_BITS_MAX * longest + HOLD_SAMPLES +
                RELEASE_SAMPLES + spread;

    return hi >= (double)from && lo <= (double)from + (double)count;
}

static int32_t quantise(double v)
{
    double r = floor(v + 0.5);

    if (r > 511.0) {
        r = 511.0;
    } else if (r < -512.0) {
        r = -512.0;
    }
    return (int32_t)r;
}

/* Receiver impairments and packing for one sample at absolute time `at`. */
static uint32_t receive(const dect_synth_channel_t *c, synth_iq_t v, int64_t at, double q_gain,
                        double q_cos, double q_sin)
{
    double i = v.re;
    double q = v.im;
    int32_t wi;
    int32_t wq;
    uint32_t word;

    if (c->noise_sigma > 0.0) {
        /* Box-Muller on two uniforms; 2^-53 scales 53 random bits to [0, 1). */
        uint64_t a = hash_at(DOMAIN_NOISE, c->seed, 2u * (uint64_t)at);
        uint64_t d = hash_at(DOMAIN_NOISE, c->seed, 2u * (uint64_t)at + 1u);
        double u1 = (double)((a >> 11) + 1u) * (1.0 / 9007199254740992.0);
        double u2 = (double)(d >> 11) * (1.0 / 9007199254740992.0);
        double radius = c->noise_sigma * sqrt(-2.0 * log(u1));

        i += radius * cos(2.0 * SYNTH_PI * u2);
        q += radius * sin(2.0 * SYNTH_PI * u2);
    }
    q = q_gain * (q * q_cos + i * q_sin);
    i += c->dc_i;
    q += c->dc_q;
    wi = quantise(i);
    wq = quantise(q);
    if (c->swap_iq != 0u) {
        int32_t t = wi;

        wi = wq;
        wq = t;
    }
    word = dect_iq_pack((int16_t)wi, (int16_t)wq);
    if (c->junk_high_bits != 0u) {
        word |= (uint32_t)(hash_at(DOMAIN_JUNK, c->seed, (uint64_t)at) >> 52) << 20;
    }
    return word;
}

dect_status_t dect_synth_render(const dect_synth_channel_t *channel, const dect_synth_burst_t *bursts,
                                size_t burst_count, int64_t first_sample, uint32_t *words,
                                size_t count)
{
    synth_iq_t acc[CHUNK_SAMPLES];
    synth_packet_t packet;
    double q_gain;
    double q_cos;
    double q_sin;
    size_t done;
    size_t i;

    if (channel == NULL || words == NULL || count == 0u || (bursts == NULL && burst_count != 0u) ||
        !channel_ok(channel) || (double)first_sample > TIME_LIMIT ||
        (double)first_sample < -TIME_LIMIT || (double)count > TIME_LIMIT) {
        return DECT_E_ARG;
    }
    for (i = 0; i < burst_count; i++) {
        if (!burst_ok(&bursts[i])) {
            return DECT_E_ARG;
        }
    }
    q_gain = pow(10.0, channel->iq_gain_imbalance_db / 20.0);
    q_cos = cos(channel->iq_phase_error_deg * SYNTH_PI / 180.0);
    q_sin = sin(channel->iq_phase_error_deg * SYNTH_PI / 180.0);

    for (done = 0; done < count; done += CHUNK_SAMPLES) {
        size_t len = (count - done < CHUNK_SAMPLES) ? count - done : CHUNK_SAMPLES;
        int64_t from = first_sample + (int64_t)done;

        memset(acc, 0, sizeof acc);
        for (i = 0; i < burst_count; i++) {
            const dect_synth_burst_t *b = &bursts[i];

            if (!may_touch(b, from, len)) {
                continue;
            }
            prepare(b, &packet);
            add_path(b, &packet, 0.0, 1.0, 0.0, from, len, acc);
            if (b->echo_gain > 0.0) {
                add_path(b, &packet, b->echo_delay_samples, b->echo_gain, b->echo_phase_rad, from,
                         len, acc);
            }
        }
        for (i = 0; i < len; i++) {
            words[done + i] =
                receive(channel, acc[i], from + (int64_t)i, q_gain, q_cos, q_sin);
        }
    }
    return DECT_OK;
}

double dect_synth_noise_sigma(double amplitude, double ebn0_db)
{
    double samples_per_bit = (double)DECT_SAMPLE_RATE_HZ / (double)DECT_SYMBOL_RATE_HZ;

    return amplitude * sqrt(samples_per_bit / (2.0 * pow(10.0, ebn0_db / 10.0)));
}

double dect_synth_slot_start(uint32_t frame, uint32_t slot)
{
    uint64_t slots = (uint64_t)frame * DECT_SLOTS + slot;

    return (double)slots * (double)DECT_FRAME_TICKS / (double)DECT_SLOTS;
}
