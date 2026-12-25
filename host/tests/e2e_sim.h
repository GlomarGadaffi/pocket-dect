/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Host simulation of the whole receive path, shared by dect_e2e_test and tools/dect_sweep: transmitters on the air
 * (dect_synth), a receiver whose crystal is off, captures planned by dect_sched and laid out in memory as
 * esp_sdr_rx_capture_span_at() leaves them, then dect_phy and dect_tracker as firmware/dect_scan/main/app_main.c
 * calls them.
 *
 * Time. "True" ticks are 1/16 us. A receiver whose crystal runs fast by e takes (1 + e) samples per true tick, and
 * its CPU counts 15 cycles per sample. Its local oscillator is off by (1 + e) / (1 + c) - 1, c being the correction
 * it was told, and its scheduler converts cycles to frame ticks with the same c. dect_synth renders on a sample
 * grid of exactly 16 MS/s, so each packet is handed to it in receiver samples, with the frequency and the symbol
 * rate scaled to match.
 *
 * Not modelled: the analog filter and its images, multipath, phase noise, gain steps, other services in the band,
 * and any difference between dect_synth's GFSK and a real transmitter.
 *
 * A packet counts as "on air" for a capture when p0 is at least 64 samples in and a63 ends at least 64 before the
 * end (gate P9 of docs/ARCHITECTURE.md).
 */
#ifndef E2E_SIM_H
#define E2E_SIM_H

#include <math.h>
#include <stdint.h>
#include <string.h>

#include "dect_mask.h"
#include "dect_phy.h"
#include "dect_sched.h"
#include "dect_synth.h"
#include "dect_tracker.h"

#include "../../firmware/dect_scan/main/capture_clip.h"

#define SIM_TX_MAX 8u
#define SIM_AIR_MAX (SIM_TX_MAX * 4u)
#define SIM_BURSTS_MAX 64u /* as app_main.c */
#define SIM_QT_FRAME 8u    /* of 16: where the static system information goes */
#define SIM_LEAD_CYCLES 480000u /* RADIO_LEAD_CYCLES */
/* Processing per capture: the estimate in docs/ARCHITECTURE.md section 5.2, not a measurement. */
#define SIM_PROCESSING_CYCLES (108u * 240000u)

#define SIM_UNIT 15360u  /* samples per bank visit (esp_sdr_rx_span.c SPAN_UNIT) */
#define SIM_RING 16384u  /* words per bank */
#define SIM_LATE_MAX 768u
#define SIM_TOTAL_MAX (DECT_SPAN_SAMPLES + SIM_LATE_MAX + 16u)

typedef struct {
    uint8_t rfpi[DECT_RFPI_BYTES];
    uint8_t handset; /* 0 base, 1 handset (sends identity only) */
    uint8_t carrier; /* index 0..4 */
    uint8_t slot;    /* slot of its own frame */
    double frame_offset; /* true ticks at which its frame 0 starts */
    double freq_hz;      /* carrier error */
    double timing_ppm;   /* frame and symbol clock error, positive = fast */
    double amplitude;    /* LSB */
} sim_tx_t;

typedef struct {
    const sim_tx_t *tx;
    uint32_t tx_count;
    double crystal_ppm; /* receiver crystal error, positive = fast */
    int32_t corr_ppb;   /* correction the receiver applies */
    double noise_sigma;
    double dc_i;
    double dc_q;
    double iq_gain_db;
    double iq_phase_deg;
    uint32_t seed;
} sim_config_t;

typedef struct {
    uint32_t captures;
    uint32_t on_air;      /* transmitted packets lying wholly (S and A) inside a capture */
    uint32_t decoded;     /* of those, reported with the right A field */
    uint32_t reports;     /* everything dect_phy reported */
    uint32_t bad_crc;     /* reports whose R-CRC failed */
    uint32_t unexplained; /* R-CRC good reports that match no transmitted packet */
    uint32_t confirmed_after[SIM_TX_MAX]; /* captures until this base was confirmed; 0 = never */
    uint32_t anchor_phase[SIM_TX_MAX];    /* true anchor at the latest static message decoded */
    uint8_t anchor_known[SIM_TX_MAX];
} sim_stats_t;

typedef struct {
    dect_phy_t phy;
    dect_sched_t sched;
    dect_tracker_t tracker;
    uint64_t now;
    uint32_t rng;
    /* the latest capture */
    dect_capture_t capture;
    int64_t first; /* receiver sample number of capture sample 0 */
    uint64_t t0;
    dect_burst_t bursts[SIM_BURSTS_MAX];
    size_t burst_count;
    uint32_t linear[SIM_TOTAL_MAX];
    uint32_t bank[3][SIM_RING];
} sim_t;

/* One transmitted packet, in receiver samples. */
typedef struct {
    double p0;
    double frame_start; /* of its frame's slot 0 */
    uint32_t tx;
    uint8_t expected[6]; /* header and tail */
} sim_air_t;

static inline uint32_t sim_random(sim_t *s, uint32_t below)
{
    s->rng ^= s->rng << 13;
    s->rng ^= s->rng >> 17;
    s->rng ^= s->rng << 5;
    return s->rng % below;
}

static inline double sim_ratio(const sim_config_t *cfg)
{
    return (1.0 + cfg->crystal_ppm * 1e-6) / (1.0 + (double)cfg->corr_ppb * 1e-9);
}

/* The offset from nominal that the receiver should report for this transmitter, Hz. */
static inline double sim_expected_offset(const sim_config_t *cfg, const sim_tx_t *tx)
{
    const double nominal = (double)dect_carrier_offset_hz(tx->carrier);
    const double baseband = nominal + tx->freq_hz - (double)DECT_LO_HZ * (sim_ratio(cfg) - 1.0);

    return baseband / (1.0 + cfg->crystal_ppm * 1e-6) - nominal;
}

/* The packet transmitter `t` sends in its frame `frame`, as dect_synth takes it and as the test expects it. */
static inline void sim_packet(const sim_config_t *cfg, uint32_t t, uint32_t frame, dect_synth_burst_t *b,
                              sim_air_t *air)
{
    const sim_tx_t *tx = &cfg->tx[t];
    const double e = cfg->crystal_ppm * 1e-6;
    const double own = 1.0 + tx->timing_ppm * 1e-6;
    const int qt = tx->handset == 0u && (frame % 16u) == SIM_QT_FRAME;

    memset(b, 0, sizeof *b);
    b->start_sample = (tx->frame_offset + dect_synth_slot_start(frame, tx->slot) / own) * (1.0 + e);
    b->freq_offset_hz = sim_expected_offset(cfg, tx);
    b->clock_ppm = (own / (1.0 + e) - 1.0) * 1e6;
    b->amplitude = tx->amplitude;
    b->phase_rad = 0.7 * (double)(frame % 9u) + (double)t;
    b->seed = frame * 64u + t;
    b->carrier = tx->carrier;
    b->direction = (uint8_t)(tx->handset != 0u ? DECT_DIR_PP : DECT_DIR_FP);
    b->header = (uint8_t)(qt ? 0x8E : 0x6E); /* TA 100 (Qt) or 011 (Nt), BA 111 */
    if (qt) {
        /* EN 300 175-3 static system information: NR 0, SN; SP 0, carriers 0-9; CN; PSCN 7 */
        b->tail[0] = (uint8_t)(tx->slot % 12u);
        b->tail[1] = 0x03u;
        b->tail[2] = 0xFFu;
        b->tail[3] = (uint8_t)(DECT_CARRIER_NUMBER_BASE + tx->carrier);
        b->tail[4] = 0x07u;
    } else {
        memcpy(b->tail, tx->rfpi, DECT_RFPI_BYTES);
    }
    air->p0 = b->start_sample;
    air->frame_start = (tx->frame_offset + (double)frame * (double)DECT_FRAME_TICKS / own) * (1.0 + e);
    air->tx = t;
    air->expected[0] = b->header;
    memcpy(&air->expected[1], b->tail, 5);
}

/* Every packet that can reach receiver samples [from, from + count). Returns how many. */
static inline size_t sim_air(const sim_config_t *cfg, int64_t from, size_t count, dect_synth_burst_t *bursts,
                             sim_air_t *air)
{
    const double e = cfg->crystal_ppm * 1e-6;
    size_t n = 0;

    for (uint32_t t = 0; t < cfg->tx_count && t < SIM_TX_MAX; t++) {
        const double true_from = (double)from / (1.0 + e) - cfg->tx[t].frame_offset;
        const double true_to = (double)(from + (int64_t)count) / (1.0 + e) - cfg->tx[t].frame_offset;
        int64_t frame = (int64_t)floor(true_from / (double)DECT_FRAME_TICKS) - 1;
        const int64_t last = (int64_t)floor(true_to / (double)DECT_FRAME_TICKS) + 1;

        for (frame = frame < 0 ? 0 : frame; frame <= last && n < SIM_AIR_MAX; frame++) {
            sim_packet(cfg, t, (uint32_t)frame, &bursts[n], &air[n]);
            /* skip what cannot touch the window: a packet is under 7000 samples */
            if (air[n].p0 < (double)(from + (int64_t)count) + 100.0 && air[n].p0 + 7000.0 > (double)from) {
                n++;
            }
        }
    }
    return n;
}

static inline void sim_channel(const sim_config_t *cfg, dect_synth_channel_t *channel)
{
    memset(channel, 0, sizeof *channel);
    channel->noise_sigma = cfg->noise_sigma;
    channel->dc_i = cfg->dc_i;
    channel->dc_q = cfg->dc_q;
    channel->iq_gain_imbalance_db = cfg->iq_gain_db;
    channel->iq_phase_error_deg = cfg->iq_phase_deg;
    channel->seed = cfg->seed;
    channel->junk_high_bits = 1;
}

/* Append the runs of `count` words that start at ring offset `from`, as add_segments() in esp_sdr_rx_span.c. */
static inline void sim_add_segments(dect_capture_t *c, const uint32_t *bank, uint32_t from, uint32_t count)
{
    from %= SIM_RING;
    while (count != 0u && c->segs < DECT_CAPTURE_SEGS_MAX) {
        const uint32_t n = count < SIM_RING - from ? count : SIM_RING - from;

        c->seg[c->segs].words = bank + from;
        c->seg[c->segs].count = n;
        c->segs++;
        count -= n;
        from = 0;
    }
}

/*
 * Render the capture that starts at receiver sample s->first and lay it out in three ring banks: unit 0 from ring
 * offset 0, each later unit where the previous one ended, a bank switch being late by a few samples (now and then
 * by hundreds). The result is clipped to DECT_SPAN_SAMPLES by the firmware's own function.
 */
static inline dect_status_t sim_record(sim_t *s, const sim_config_t *cfg, const dect_synth_burst_t *bursts, size_t n)
{
    dect_synth_channel_t channel;
    const uint32_t late1 = 1u + sim_random(s, sim_random(s, 16u) == 0u ? 700u : 24u);
    const uint32_t late2 = late1 + 1u + sim_random(s, 24u);
    const uint32_t unit0 = SIM_UNIT + late1;
    const uint32_t unit1 = SIM_UNIT + late2 - late1;
    const uint32_t total = unit0 + unit1 + SIM_UNIT;
    const uint32_t lengths[3] = {unit0, unit1, SIM_UNIT};
    uint32_t at = 0;
    dect_status_t rc;

    sim_channel(cfg, &channel);
    rc = dect_synth_render(&channel, bursts, n, s->first, s->linear, total);
    if (rc != DECT_OK) {
        return rc;
    }
    memset(s->bank, 0x55, sizeof s->bank);
    memset(&s->capture, 0, sizeof s->capture);
    for (uint32_t u = 0; u < 3u; u++) {
        for (uint32_t i = 0; i < lengths[u]; i++) {
            s->bank[u][(at + i) % SIM_RING] = s->linear[at + i];
        }
        sim_add_segments(&s->capture, s->bank[u], at, lengths[u]);
        at += lengths[u];
    }
    return capture_clip(&s->capture, DECT_SPAN_SAMPLES);
}

static inline dect_status_t sim_init(sim_t *s, const sim_config_t *cfg)
{
    static const dect_phy_config_t phy_config = {0x1F, DECT_PHY_SYNC_ERRORS_DEFAULT};
    dect_status_t rc;

    s->now = 0;
    s->rng = cfg->seed * 2654435761u + 1u;
    rc = dect_phy_init(&s->phy, &phy_config);
    if (rc == DECT_OK) {
        rc = dect_sched_init(&s->sched, 0, cfg->corr_ppb);
    }
    if (rc == DECT_OK) {
        rc = dect_tracker_init(&s->tracker);
    }
    return rc;
}

/* The receiver ticks (the scheduler's clock) of receiver sample number `sample`. */
static inline double sim_ticks(const sim_config_t *cfg, double sample)
{
    return sample / (1.0 + (double)cfg->corr_ppb * 1e-9);
}

static inline uint32_t sim_phase(double ticks)
{
    return (uint32_t)fmod(floor(ticks + 0.5), (double)DECT_FRAME_TICKS);
}

/* One capture: plan, record, demodulate, track, and compare with what was sent. */
static inline dect_status_t sim_step(sim_t *s, const sim_config_t *cfg, sim_stats_t *st)
{
    dect_synth_burst_t tx_bursts[SIM_AIR_MAX];
    sim_air_t air[SIM_AIR_MAX];
    uint8_t heard[SIM_AIR_MAX];
    dect_obs_t obs[SIM_BURSTS_MAX];
    dect_sched_plan_t plan;
    size_t used = 0;
    size_t n;
    size_t bases = 0;
    dect_status_t rc;

    rc = dect_sched_next(&s->sched, s->now, SIM_LEAD_CYCLES, &plan);
    if (rc != DECT_OK) {
        return rc;
    }
    /* t0 is read just before the engine starts; the first sample follows within a few */
    s->t0 = plan.at_cycles + sim_random(s, DECT_SCHED_CYCLES_PER_TICK);
    s->first = (int64_t)(s->t0 / DECT_SCHED_CYCLES_PER_TICK + 1u + sim_random(s, 3u));
    s->now = s->t0 + (uint64_t)DECT_SPAN_SAMPLES * DECT_SCHED_CYCLES_PER_TICK + SIM_PROCESSING_CYCLES;

    n = sim_air(cfg, s->first, SIM_TOTAL_MAX, tx_bursts, air);
    rc = sim_record(s, cfg, tx_bursts, n);
    if (rc != DECT_OK) {
        return rc;
    }
    rc = dect_phy_process(&s->phy, &s->capture, s->bursts, SIM_BURSTS_MAX, &s->burst_count);
    if (rc != DECT_OK) {
        return rc;
    }
    st->captures++;
    st->reports += (uint32_t)s->burst_count;
    memset(heard, 0, sizeof heard);

    for (size_t i = 0; i < s->burst_count; i++) {
        const dect_burst_t *b = &s->bursts[i];
        dect_obs_t *o = &obs[used];
        dect_afield_t a;
        int found = 0;

        memset(o, 0, sizeof *o);
        if (dect_sched_time(&s->sched, s->t0, b->start_sample, &o->time_ticks) != DECT_OK) {
            continue;
        }
        o->freq_offset_hz = b->freq_offset_hz;
        o->power = b->power;
        o->carrier = b->carrier;
        o->direction = b->direction;
        memcpy(o->afield, b->afield, DECT_AFIELD_BYTES);
        used++;
        if (dect_mac_parse(b->afield, &a) != DECT_OK) {
            st->bad_crc++;
            continue;
        }
        for (size_t k = 0; k < n && !found; k++) {
            const sim_tx_t *tx = &cfg->tx[air[k].tx];
            const double apart = (double)s->first + (double)b->start_sample - air[k].p0;

            if (fabs(apart) <= 32.0 && b->carrier == tx->carrier && (b->direction != 0u) == (tx->handset != 0u) &&
                memcmp(b->afield, air[k].expected, 6) == 0) {
                found = 1;
                heard[k] = 1;
                if ((b->afield[0] >> 5) == 4u) { /* a static message: where should the anchor be now? */
                    for (uint32_t t = 0; t < cfg->tx_count; t++) {
                        if (cfg->tx[t].handset == 0u && t == air[k].tx) {
                            st->anchor_phase[t] = sim_phase(sim_ticks(cfg, air[k].frame_start));
                            st->anchor_known[t] = 1;
                        }
                    }
                }
            }
        }
        if (!found) {
            st->unexplained++;
        }
    }
    for (size_t k = 0; k < n; k++) {
        const double at = air[k].p0 - (double)s->first;

        if (at >= 64.0 && at + 1334.0 + 64.0 <= (double)DECT_SPAN_SAMPLES) {
            st->on_air++;
            st->decoded += heard[k];
        }
    }
    rc = dect_tracker_add(&s->tracker, obs, used);
    if (rc != DECT_OK) {
        return rc;
    }
    rc = dect_tracker_count(&s->tracker, &bases);
    for (size_t i = 0; rc == DECT_OK && i < bases; i++) {
        dect_base_t base;

        rc = dect_tracker_get(&s->tracker, i, &base);
        for (uint32_t t = 0; rc == DECT_OK && t < cfg->tx_count; t++) {
            if (cfg->tx[t].handset == 0u && base.confirmed != 0u && st->confirmed_after[t] == 0u &&
                memcmp(base.rfpi, cfg->tx[t].rfpi, DECT_RFPI_BYTES) == 0) {
                st->confirmed_after[t] = st->captures;
            }
        }
    }
    return rc;
}

static inline dect_status_t sim_run(sim_t *s, const sim_config_t *cfg, uint32_t captures, sim_stats_t *st)
{
    dect_status_t rc = sim_init(s, cfg);

    memset(st, 0, sizeof *st);
    for (uint32_t i = 0; rc == DECT_OK && i < captures; i++) {
        rc = sim_step(s, cfg, st);
    }
    return rc;
}

/* The tracker's entry for this identity; 0 if there is none. */
static inline int sim_find(const sim_t *s, const uint8_t rfpi[DECT_RFPI_BYTES], dect_base_t *out)
{
    size_t bases = 0;

    if (dect_tracker_count(&s->tracker, &bases) != DECT_OK) {
        return 0;
    }
    for (size_t i = 0; i < bases; i++) {
        if (dect_tracker_get(&s->tracker, i, out) == DECT_OK && memcmp(out->rfpi, rfpi, DECT_RFPI_BYTES) == 0) {
            return 1;
        }
    }
    return 0;
}

/* Distance between two frame phases. */
static inline uint32_t sim_phase_error(uint32_t a, uint32_t b)
{
    const uint32_t d = a >= b ? a - b : b - a;

    return d <= DECT_FRAME_TICKS - d ? d : DECT_FRAME_TICKS - d;
}

#endif /* E2E_SIM_H */
