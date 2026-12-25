/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * DECT receive PHY, fixed point. First the mean of I and of Q over the capture (LO leakage) is measured; then
 * one carrier at a time over the whole capture:
 *
 *   16 MS/s words, less that mean -> mix to the carrier -> [1 3 3 1] decimator to 8 MS/s
 *     -> 24-tap polyphase low-pass, resampling by 72/125 to 4.608 MS/s (4 samples per symbol)
 *     -> FM discriminator (angle of y[n] conj y[n-1]) -> [1 2 1] smoothing
 *     -> S-field search over a 32-symbol window -> 64 A-field bits
 *
 * The S field holds 16 ones and 16 zeros, so correlating it needs no knowledge of the frequency
 * offset, and the mean of the discriminator over it is that offset. That mean is the slicing level.
 *
 * Images and clipping products are dropped after all carriers are done (only possible if the source
 * carrier is enabled): a report that repeats a packet's A field 20 dB down, or that is weaker at all and
 * has its exact complement with the other direction's S field.
 *
 * Privacy: the only demodulated history kept is the 128-sample (32-symbol) window; after a match,
 * exactly 64 bits are taken forward from it. The signal buffers are wiped before returning.
 *
 * Right shifts of negative values are arithmetic on every supported compiler (MSVC, GCC).
 */
#include <string.h>

#include "dect_phy.h"
#include "dect_phy_tables.h"

#define SPS 4u                    /* samples per symbol at the discriminator */
#define WINDOW 128u               /* S field: 32 symbols */
#define WINDOW_MASK (WINDOW - 1u)
#define AFIELD_BITS 64u

#define BLOCK_PAIRS 512u          /* input samples mixed per pass: twice this */
#define HISTORY (DECT_PHY_FIR_TAPS - 1u)
#define VLEN (HISTORY + BLOCK_PAIRS)
#define FLUSH_SAMPLES 128u        /* zeros after the capture, to push the filters' tail out */

#define RESAMPLE_NUM 125u         /* output m is at m * 125 / 72 decimator samples */
#define RESAMPLE_DEN DECT_PHY_FIR_PHASES

/* First index at which the window holds only settled samples. */
#define SEARCH_START 127u
/* A match is taken once this many samples have passed without a better one. */
#define PEAK_SETTLE 2u
/* A second match this soon after a packet (420 symbols: its own B field) must be 3 dB stronger. */
#define HOLDOFF_SAMPLES (420u * SPS)
/* Offsets beyond this are leakage from another carrier, not a DECT transmitter (limit: 50 kHz). */
#define OFFSET_LIMIT_HZ 400000
/* A report this close in time to a 20 dB stronger one with the same or the inverted A field is its
 * image or clipping product (the same interval as DECT_TRACKER_DUP_TICKS). An image of a base packet
 * comes out as a handset packet with every bit inverted; no transmitter sends that at the same instant,
 * so such a report only has to be the weaker one. Image rejection can be well under 20 dB. */
#define COPY_TICKS 200
#define COPY_POWER_RATIO 100u
#define COPY_MARK 0xFFu

#define S_BASE 0xAAAAE98Au        /* s0 first, in bit 31 (EN 300 175-2 clause 4.6) */
#define S_HANDSET 0x55551675u

#define STATE_MAGIC 0x44504859u   /* "DPHY" */

typedef struct {
    uint32_t n;      /* discriminator index of s31 */
    int32_t score;   /* magnitude of the 32-symbol correlation */
    uint8_t dir;
    uint8_t active;
} candidate_t;

typedef struct {
    uint32_t n;       /* index of s31 */
    uint32_t next;    /* nominal index of the next A bit */
    uint32_t bits;    /* bits taken so far */
    int32_t level;    /* 2 * window sum: slicing level for soft * 256 */
    int32_t frac;     /* sampling instant relative to the index, Q8, -128..128 */
    int32_t offset_hz;
    int32_t start;
    uint64_t power_sum;
    uint8_t dir;
    uint8_t errors;
    uint8_t active;
    uint8_t afield[DECT_PHY_AFIELD_BYTES];
} collector_t;

typedef struct {
    uint32_t magic;
    uint8_t carrier_mask;
    uint8_t max_errors;

    /* mixer and decimator */
    int32_t dc_i; /* the capture's mean, subtracted from every sample */
    int32_t dc_q;
    uint32_t nco_index;
    uint32_t nco_step;
    int32_t hist_i[2];
    int32_t hist_q[2];
    int16_t vi[VLEN];
    int16_t vq[VLEN];

    /* resampler and discriminator */
    uint32_t v_next;  /* buffer index of the newest sample the next output needs */
    uint32_t phase;
    int32_t prev_i;
    int32_t prev_q;
    int32_t d1;
    int32_t d2;

    /* the 32-symbol window */
    uint32_t n;
    int32_t soft_sum;
    uint64_t power_sum;
    int16_t soft[WINDOW];
    uint32_t power[WINDOW];

    candidate_t cand;
    collector_t col;
    uint32_t last_n;
    uint64_t last_power;
    uint8_t have_last;
} phy_state_t;

_Static_assert(sizeof(phy_state_t) <= DECT_PHY_STATE_BYTES, "dect_phy_t too small");
_Static_assert(_Alignof(phy_state_t) <= _Alignof(dect_phy_t), "dect_phy_t under-aligned");
_Static_assert(BLOCK_PAIRS >= DECT_PHY_FIR_TAPS, "history overlaps the block");

typedef struct {
    const dect_capture_t *capture;
    uint32_t seg;
    uint32_t at;
    uint32_t fill; /* the word read past the end: the capture's mean, so it mixes to zero */
} cursor_t;

typedef struct {
    dect_burst_t *bursts;
    size_t capacity;
    size_t count;
    uint32_t total; /* samples in the capture */
    int32_t dc_i;   /* mean of I and Q over the capture */
    int32_t dc_q;
    uint8_t carrier;
    uint8_t full;
} sink_t;

/* The next input sample, the fill word past the end of the capture. */
static uint32_t next_word(cursor_t *c)
{
    const dect_iq_seg_t *seg;
    uint32_t word;

    if (c->seg >= c->capture->segs) {
        return c->fill;
    }
    seg = &c->capture->seg[c->seg];
    word = seg->words[c->at];
    c->at++;
    if (c->at >= seg->count) {
        c->seg++;
        c->at = 0u;
    }
    return word;
}

/* Sum over n samples divided by n, rounded to nearest, halves away from zero. n > 0. */
static int32_t rounded_mean(int64_t sum, uint32_t n)
{
    const int64_t half = (int64_t)(n / 2u);

    return (int32_t)(((sum >= 0) ? sum + half : sum - half) / (int64_t)n);
}

/* Mean I and Q of a validated capture of `total` samples. */
static void capture_mean(const dect_capture_t *capture, uint32_t total, int32_t *mean_i,
                         int32_t *mean_q)
{
    int64_t sum_i = 0;
    int64_t sum_q = 0;
    uint32_t s;
    uint32_t k;

    for (s = 0u; s < capture->segs; s++) {
        for (k = 0u; k < capture->seg[s].count; k++) {
            sum_i += dect_iq_i(capture->seg[s].words[k]);
            sum_q += dect_iq_q(capture->seg[s].words[k]);
        }
    }
    *mean_i = rounded_mean(sum_i, total);
    *mean_q = rounded_mean(sum_q, total);
}

/* Remove the mean and mix one sample to the carrier: multiply by e^(-j theta). Result in Q4;
 * |i|, |q| <= 1023 after the mean, so at most 23152. */
static void mix(phy_state_t *st, uint32_t word, int32_t *out_i, int32_t *out_q)
{
    const int32_t i = dect_iq_i(word) - st->dc_i;
    const int32_t q = dect_iq_q(word) - st->dc_q;
    const int32_t c = dect_phy_nco[2u * st->nco_index];
    const int32_t s = dect_phy_nco[2u * st->nco_index + 1u];

    *out_i = (i * c + q * s + 512) >> 10;
    *out_q = (q * c - i * s + 512) >> 10;
    st->nco_index += st->nco_step;
    if (st->nco_index >= DECT_PHY_NCO_PERIOD) {
        st->nco_index -= DECT_PHY_NCO_PERIOD;
    }
}

/* Mix and decimate `pairs` sample pairs into vi/vq after the history. */
static void front_end(phy_state_t *st, cursor_t *cursor, uint32_t pairs)
{
    uint32_t j;

    for (j = 0u; j < pairs; j++) {
        int32_t ai;
        int32_t aq;
        int32_t bi;
        int32_t bq;

        mix(st, next_word(cursor), &ai, &aq);
        mix(st, next_word(cursor), &bi, &bq);
        st->vi[HISTORY + j] = (int16_t)((st->hist_i[0] + 3 * (st->hist_i[1] + ai) + bi + 4) >> 3);
        st->vq[HISTORY + j] = (int16_t)((st->hist_q[0] + 3 * (st->hist_q[1] + aq) + bq + 4) >> 3);
        st->hist_i[0] = ai;
        st->hist_i[1] = bi;
        st->hist_q[0] = aq;
        st->hist_q[1] = bq;
    }
}

static int32_t clamp16(int32_t v)
{
    if (v > 32767) {
        return 32767;
    }
    if (v < -32767) {
        return -32767;
    }
    return v;
}

/* Low-pass at one resampler instant: `newest` indexes the latest decimator sample used. */
static int32_t fir(const int16_t *v, uint32_t newest, const int16_t *h)
{
    int32_t acc = 16384;
    uint32_t k;

    for (k = 0u; k < DECT_PHY_FIR_TAPS; k++) {
        acc += (int32_t)h[k] * v[newest - k];
    }
    return clamp16(acc >> 15);
}

/* Angle of x + jy, 65536 units per turn, -32768..32767. */
static int32_t angle(int32_t y, int32_t x)
{
    const uint32_t ax = (x < 0) ? 0u - (uint32_t)x : (uint32_t)x;
    const uint32_t ay = (y < 0) ? 0u - (uint32_t)y : (uint32_t)y;
    const uint32_t big = (ax > ay) ? ax : ay;
    const uint32_t small = (ax > ay) ? ay : ax;
    uint32_t shift = 0u;
    uint32_t ratio;
    uint32_t index;
    int32_t a;

    if (big == 0u) {
        return 0;
    }
    while (shift < 16u && (big >> shift) > 0xFFFFu) {
        shift++;
    }
    ratio = ((small >> shift) << 14) / (big >> shift); /* Q14, 0..16384 */
    index = ratio >> 6;
    a = dect_phy_atan[index];
    if (index < DECT_PHY_ATAN_ENTRIES - 1u) {
        a += ((dect_phy_atan[index + 1u] - a) * (int32_t)(ratio & 63u) + 32) >> 6;
    }
    if (ay > ax) {
        a = 16384 - a;
    }
    if (x < 0) {
        a = 32768 - a;
    }
    if (y < 0) {
        a = -a;
    }
    return (a > 32767) ? 32767 : a;
}

static uint32_t ones(uint32_t v)
{
    v = v - ((v >> 1) & 0x55555555u);
    v = (v & 0x33333333u) + ((v >> 2) & 0x33333333u);
    v = (v + (v >> 4)) & 0x0F0F0F0Fu;
    return (v * 0x01010101u) >> 24;
}

/* Correlation of the 32 symbols ending with s31 at index `n` with S_BASE. */
static int32_t correlate(const phy_state_t *st, uint32_t n)
{
    int32_t acc = 0;
    uint32_t k;

    for (k = 0u; k < 32u; k++) {
        const int32_t v = st->soft[(n - SPS * k) & WINDOW_MASK];

        acc += ((S_BASE >> k) & 1u) != 0u ? v : -v;
    }
    return acc;
}

/* The 32 symbols ending at index `n`, sliced at the window mean: s0 in bit 31. */
static uint32_t slice_window(const phy_state_t *st, uint32_t n)
{
    uint32_t bits = 0u;
    uint32_t k;

    for (k = 0u; k < 32u; k++) {
        const int32_t v = st->soft[(n - SPS * k) & WINDOW_MASK];

        bits |= (uint32_t)(v * (int32_t)WINDOW > st->soft_sum) << k;
    }
    return bits;
}

static uint32_t sync_errors(const phy_state_t *st, uint32_t n, uint8_t dir)
{
    const uint32_t want = (dir == (uint8_t)DECT_DIR_FP) ? S_BASE : S_HANDSET;

    return ones(slice_window(st, n) ^ want);
}

/*
 * Look for an S field ending at this sample. The 16 sync-word symbols are sliced first and the loop
 * stops as soon as neither pattern (the two are complements) can still be within the limit, after
 * about six symbols on noise.
 */
static void search(phy_state_t *st)
{
    uint32_t differ = 0u; /* sync-word symbols that differ from the base pattern */
    uint32_t k;
    int32_t c32;
    uint8_t dir;

    for (k = 0u; k < 16u; k++) {
        const int32_t v = st->soft[(st->n - SPS * k) & WINDOW_MASK];
        const uint32_t bit = (uint32_t)(v * (int32_t)WINDOW > st->soft_sum);

        differ += bit ^ ((S_BASE >> k) & 1u);
        if (differ > st->max_errors && k + 1u - differ > st->max_errors) {
            return;
        }
    }
    dir = (differ <= st->max_errors) ? (uint8_t)DECT_DIR_FP : (uint8_t)DECT_DIR_PP;
    if (sync_errors(st, st->n, dir) > st->max_errors) {
        return;
    }
    c32 = correlate(st, st->n);
    c32 = (c32 < 0) ? -c32 : c32;
    if (st->cand.active == 0u || c32 > st->cand.score) {
        st->cand.n = st->n;
        st->cand.score = c32;
        st->cand.dir = dir;
        st->cand.active = 1u;
    }
}

/* Vertex of the parabola through the correlation at n-1, n, n+1, in Q8 samples. */
static int32_t peak_fraction(const phy_state_t *st, uint32_t n)
{
    int32_t y0 = correlate(st, n - 1u);
    int32_t y1 = correlate(st, n);
    int32_t y2 = correlate(st, n + 1u);
    int32_t curve;
    int32_t frac;

    y0 = (y0 < 0) ? -y0 : y0;
    y1 = (y1 < 0) ? -y1 : y1;
    y2 = (y2 < 0) ? -y2 : y2;
    curve = y0 - 2 * y1 + y2; /* |y| <= 32 * 32767, so no overflow */
    if (curve >= 0) {
        return 0;
    }
    frac = (int32_t)(((int64_t)(y0 - y2) * 128) / curve);
    if (frac > 128) {
        frac = 128;
    }
    if (frac < -128) {
        frac = -128;
    }
    return frac;
}

/*
 * Capture sample at which p0 starts, from the index of s31.
 * Output m of the resampler is input time m*125/36 - (taps + 0.5) (filter delays removed); the
 * discriminator and its smoothing sit 1.5 outputs earlier; s31's centre is 31.5 symbols, that is
 * 126 * 125/36 samples, after the start of p0.
 */
static int32_t start_of(uint32_t n, int32_t frac)
{
    const int64_t n_q8 = (int64_t)n * 256 + frac;
    /* (n - 127.5) * 125/36 - (taps + 0.5), the last term being the filters' delay */
    const int64_t num = (n_q8 - 32640) * 125 - (int64_t)(2u * DECT_PHY_FIR_TAPS + 1u) * 18 * 256;
    const int64_t den = 36 * 256;

    return (int32_t)((num >= 0) ? (num + den / 2) / den : -((-num + den / 2) / den));
}

/* The window is centred on the S field: accept or drop the best match. */
static void commit(phy_state_t *st)
{
    const uint32_t n = st->cand.n;
    const uint32_t errors = sync_errors(st, n, st->cand.dir);
    const int32_t offset_hz = (int32_t)(((int64_t)st->soft_sum * 1125) / 2048);
    collector_t *col = &st->col;

    st->cand.active = 0u;
    if (errors > st->max_errors) {
        return;
    }
    if (offset_hz > OFFSET_LIMIT_HZ || offset_hz < -OFFSET_LIMIT_HZ) {
        return;
    }
    if (st->have_last != 0u && n - st->last_n < HOLDOFF_SAMPLES &&
        st->power_sum <= 2u * st->last_power) {
        return;
    }
    st->have_last = 1u;
    st->last_n = n;
    st->last_power = st->power_sum;

    memset(col, 0, sizeof *col);
    col->n = n;
    col->next = n + SPS;
    col->level = 2 * st->soft_sum;
    col->frac = peak_fraction(st, n);
    col->offset_hz = offset_hz;
    col->start = start_of(n, col->frac);
    col->power_sum = st->power_sum;
    col->dir = st->cand.dir;
    col->errors = (uint8_t)errors;
    col->active = 1u;
}

static void emit(const phy_state_t *st, sink_t *sink)
{
    const collector_t *col = &st->col;
    const uint32_t samples = (uint32_t)(WINDOW + AFIELD_BITS * SPS);
    dect_burst_t *b;

    /* a63 ends 96 symbols (12000/9 samples) after p0; it must be inside the capture. */
    if ((int64_t)col->start * 9 + 12000 > (int64_t)sink->total * 9) {
        return;
    }
    if (sink->count >= sink->capacity) {
        sink->full = 1u;
        return;
    }
    b = &sink->bursts[sink->count];
    memset(b, 0, sizeof *b);
    b->start_sample = col->start;
    b->freq_offset_hz = col->offset_hz;
    b->power = (uint32_t)((col->power_sum / samples + 128u) >> 8); /* Q8 to LSB^2 */
    b->carrier = sink->carrier;
    b->direction = col->dir;
    b->sync_errors = col->errors;
    memcpy(b->afield, col->afield, sizeof b->afield);
    sink->count++;
}

/* Called with the sample after the nominal instant in the window, so that both neighbours exist. */
static void collect(phy_state_t *st, sink_t *sink, uint32_t power)
{
    collector_t *col = &st->col;

    if (st->n > col->n + PEAK_SETTLE) {
        col->power_sum += power;
    }
    if (st->n == col->next + 1u && col->bits < AFIELD_BITS) {
        const int32_t mid = st->soft[col->next & WINDOW_MASK];
        const uint32_t side = (col->frac < 0) ? col->next - 1u : col->next + 1u;
        const int32_t mag = (col->frac < 0) ? -col->frac : col->frac;
        const int32_t v = mid * 256 + mag * (st->soft[side & WINDOW_MASK] - mid);

        if (v > col->level) {
            col->afield[col->bits / 8u] |= (uint8_t)(0x80u >> (col->bits % 8u));
        }
        col->bits++;
        col->next += SPS;
    }
    if (st->n == col->n + AFIELD_BITS * SPS + PEAK_SETTLE) {
        emit(st, sink);
        col->active = 0u;
    }
}

/* One resampler output: discriminate, smooth, slide the window, search. */
static void demodulate(phy_state_t *st, sink_t *sink, int32_t i, int32_t q)
{
    const int32_t re = i * st->prev_i + q * st->prev_q; /* |i|,|q| <= 32767: fits */
    const int32_t im = q * st->prev_i - i * st->prev_q;
    const int32_t d = angle(im, re);
    const int32_t soft = (d + 2 * st->d1 + st->d2) >> 2;
    const uint32_t power = (uint32_t)(i * i) + (uint32_t)(q * q);
    const uint32_t slot = st->n & WINDOW_MASK;

    st->prev_i = i;
    st->prev_q = q;
    st->d2 = st->d1;
    st->d1 = d;
    st->soft_sum += soft - st->soft[slot];
    st->soft[slot] = (int16_t)soft;
    st->power_sum += power;
    st->power_sum -= st->power[slot];
    st->power[slot] = power;

    if (st->col.active != 0u) {
        collect(st, sink, power);
    }
    if (st->n >= SEARCH_START) {
        search(st);
        if (st->cand.active != 0u && st->n >= st->cand.n + PEAK_SETTLE) {
            commit(st);
        }
    }
    st->n++;
}

static void carrier_reset(phy_state_t *st, uint32_t carrier)
{
    const uint8_t mask = st->carrier_mask;
    const uint8_t max_errors = st->max_errors;
    /* Offsets are whole multiples of 32 kHz = 16 MHz / 500. */
    const int32_t step = dect_carrier_offset_hz(carrier) / 32000;

    memset(st, 0, sizeof *st);
    st->magic = STATE_MAGIC;
    st->carrier_mask = mask;
    st->max_errors = max_errors;
    st->nco_step = (uint32_t)((step < 0) ? step + (int32_t)DECT_PHY_NCO_PERIOD : step);
    st->v_next = HISTORY;
}

static void run_carrier(phy_state_t *st, const dect_capture_t *capture, sink_t *sink)
{
    const uint32_t pairs_total = (sink->total + FLUSH_SAMPLES + 1u) / 2u;
    cursor_t cursor = { capture, 0u, 0u, dect_iq_pack((int16_t)sink->dc_i, (int16_t)sink->dc_q) };
    uint32_t done = 0u;

    carrier_reset(st, sink->carrier);
    st->dc_i = sink->dc_i;
    st->dc_q = sink->dc_q;
    while (done < pairs_total) {
        const uint32_t left = pairs_total - done;
        const uint32_t pairs = (left < BLOCK_PAIRS) ? left : BLOCK_PAIRS;
        const uint32_t end = HISTORY + pairs;

        front_end(st, &cursor, pairs);
        while (st->v_next < end) {
            const int16_t *h = dect_phy_fir[st->phase];
            const int32_t i = fir(st->vi, st->v_next, h);
            const int32_t q = fir(st->vq, st->v_next, h);

            demodulate(st, sink, i, q);
            st->phase += RESAMPLE_NUM - RESAMPLE_DEN; /* one whole step, and the rest */
            st->v_next++;
            if (st->phase >= RESAMPLE_DEN) {
                st->phase -= RESAMPLE_DEN;
                st->v_next++;
            }
        }
        /* keep the last HISTORY samples in front of the next block */
        memmove(st->vi, &st->vi[pairs], HISTORY * sizeof st->vi[0]);
        memmove(st->vq, &st->vq[pairs], HISTORY * sizeof st->vq[0]);
        st->v_next -= pairs;
        done += pairs;
    }
}

/* Is `b` an image or clipping product of `source`? */
static int is_copy(const dect_burst_t *b, const dect_burst_t *source)
{
    const int32_t apart = b->start_sample - source->start_sample;
    uint32_t same = 0u;
    uint32_t inverted = 0u;
    uint32_t k;

    if (b->carrier == source->carrier || apart > COPY_TICKS || apart < -COPY_TICKS ||
        b->power >= source->power) {
        return 0;
    }
    for (k = 0u; k < DECT_PHY_AFIELD_BYTES; k++) {
        same += (uint32_t)(b->afield[k] == source->afield[k]);
        inverted += (uint32_t)(b->afield[k] == (uint8_t)~source->afield[k]);
    }
    if (inverted == DECT_PHY_AFIELD_BYTES && b->direction != source->direction) {
        return 1; /* weaker at all is enough */
    }
    return b->power <= source->power / COPY_POWER_RATIO &&
           (same == DECT_PHY_AFIELD_BYTES || inverted == DECT_PHY_AFIELD_BYTES);
}

/*
 * Remove the copies, keeping the order. An inverted copy matters: it has the other direction's S
 * field, and dect_tracker would take it for a sign of a swapped I and Q.
 */
static size_t drop_copies(dect_burst_t *bursts, size_t count)
{
    size_t kept = 0u;
    size_t i;
    size_t j;

    for (i = 0u; i < count; i++) {
        for (j = 0u; j < count; j++) {
            if (is_copy(&bursts[i], &bursts[j]) != 0) {
                bursts[i].sync_errors = COPY_MARK;
                break;
            }
        }
    }
    for (i = 0u; i < count; i++) {
        if (bursts[i].sync_errors != COPY_MARK) {
            bursts[kept] = bursts[i];
            kept++;
        }
    }
    return kept;
}

static dect_status_t capture_total(const dect_capture_t *capture, uint32_t *total)
{
    uint32_t sum = 0u;
    uint32_t s;

    if (capture->segs < 1u || capture->segs > DECT_CAPTURE_SEGS_MAX) {
        return DECT_E_ARG;
    }
    for (s = 0u; s < capture->segs; s++) {
        const dect_iq_seg_t *seg = &capture->seg[s];

        if (seg->words == NULL || seg->count < 1u ||
            seg->count > DECT_CAPTURE_SAMPLES_MAX - sum) {
            return DECT_E_ARG;
        }
        sum += seg->count;
    }
    *total = sum;
    return DECT_OK;
}

dect_status_t dect_phy_init(dect_phy_t *phy, const dect_phy_config_t *config)
{
    phy_state_t *st;

    if (phy == NULL || config == NULL || config->carrier_mask == 0u ||
        config->carrier_mask >= (1u << DECT_CARRIERS) ||
        config->max_sync_errors > DECT_PHY_SYNC_ERRORS_LIMIT) {
        return DECT_E_ARG;
    }
    st = (phy_state_t *)(void *)phy;
    memset(st, 0, sizeof *st);
    st->magic = STATE_MAGIC;
    st->carrier_mask = config->carrier_mask;
    st->max_errors = config->max_sync_errors;
    return DECT_OK;
}

dect_status_t dect_phy_process(dect_phy_t *phy, const dect_capture_t *capture, dect_burst_t *bursts,
                               size_t capacity, size_t *count)
{
    phy_state_t *st;
    sink_t sink;
    uint32_t total = 0u;
    uint32_t c;

    if (phy == NULL || capture == NULL || bursts == NULL || count == NULL || capacity == 0u) {
        return DECT_E_ARG;
    }
    st = (phy_state_t *)(void *)phy;
    if (st->magic != STATE_MAGIC) {
        return DECT_E_STATE;
    }
    if (capture_total(capture, &total) != DECT_OK) {
        return DECT_E_ARG;
    }
    sink.bursts = bursts;
    sink.capacity = capacity;
    sink.count = 0u;
    sink.total = total;
    sink.full = 0u;
    capture_mean(capture, total, &sink.dc_i, &sink.dc_q);
    for (c = 0u; c < DECT_CARRIERS; c++) {
        if ((st->carrier_mask & (1u << c)) != 0u) {
            sink.carrier = (uint8_t)c;
            run_carrier(st, capture, &sink);
        }
    }
    carrier_reset(st, 0u); /* wipe the signal buffers */
    *count = drop_copies(bursts, sink.count);
    return (sink.full != 0u) ? DECT_E_FULL : DECT_OK;
}
