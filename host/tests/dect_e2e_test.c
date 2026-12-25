/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * The receive chain end to end on the host: dect_synth, dect_sched, dect_phy, dect_mac and the tracker, sampled
 * as e2e_sim.h describes. Every expected value is what the test transmitted (identity, slot, carrier number, frame
 * position, carrier error); the tails are written out from EN 300 175-3 as quoted in docs/research/phy-mac-spec.md
 * sections 6 to 9. dect_synth was written from the specification without reading the receiver.
 *
 *   gate G2 of docs/ARCHITECTURE.md section 10: one base and its handset
 *   five bases on the five carriers, with receiver crystal error
 *   noise only: no base
 *   the export mask over simulated captures, and the masked capture decoded again
 *
 * It leaves three files in the working directory for the decoder tests of host/CMakeLists.txt:
 *   e2e_air.iq      20 ms-and-more of continuous air with the five bases (raw capture words)
 *   e2e_noise.iq    noise only
 *   e2e_export.log  one masked capture as the firmware's `export` prints it, for tools/iq_plot.py
 */
#include <stdio.h>
#include <string.h>

#include "dect_mask.h"
#include "dect_phy.h"
#include "dect_sched.h"
#include "dect_synth.h"
#include "dect_tracker.h"
#include "e2e_sim.h"

#include "../../firmware/dect_scan/main/dect_export.c"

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

static sim_t sim;

/* One base on slot 2 of carrier index 3 and its handset on slot 14 (gate G2). */
static const sim_tx_t pair[2] = {
    {{0x00, 0x4E, 0xB4, 0xBD, 0x50}, 0, 3, 2, 0.0, 30000.0, 0.0, 100.0},
    {{0x00, 0x4E, 0xB4, 0xBD, 0x50}, 1, 3, 14, 0.0, -25000.0, 0.0, 100.0},
};

/*
 * Five unsynchronised bases, one per carrier, and one handset. Bases 0 and 3 share a slot time on neighbouring
 * carriers. Levels span 10.5 dB.
 */
static const sim_tx_t five[6] = {
    {{0x00, 0x4E, 0xB4, 0xBD, 0x50}, 0, 0, 2, 0.0, 20000.0, 0.0, 100.0},
    {{0x01, 0x23, 0x45, 0x67, 0x88}, 0, 2, 5, 37777.0, -35000.0, 0.0, 200.0},
    {{0x02, 0x9A, 0xBC, 0xDE, 0xF0}, 0, 4, 9, 101003.0, 45000.0, 5.0, 60.0},
    {{0x00, 0x11, 0x22, 0x33, 0x40}, 0, 1, 2, 0.0, -15000.0, -5.0, 130.0},
    {{0x03, 0x55, 0x66, 0x77, 0x99}, 0, 3, 11, 150500.0, 5000.0, 0.0, 100.0},
    {{0x00, 0x4E, 0xB4, 0xBD, 0x50}, 1, 0, 14, 0.0, -10000.0, 0.0, 100.0},
};

static void check_bases(const char *name, const sim_config_t *cfg, const sim_stats_t *st)
{
    uint32_t expected_bases = 0;
    size_t bases = 0;
    dect_tracker_stats_t ts;

    for (uint32_t t = 0; t < cfg->tx_count; t++) {
        const sim_tx_t *tx = &cfg->tx[t];
        dect_base_t b;
        uint32_t anchor_error;
        double offset_error;

        if (tx->handset != 0u) {
            continue;
        }
        expected_bases++;
        memset(&b, 0, sizeof b);
        if (!sim_find(&sim, tx->rfpi, &b)) {
            CHECK(0, "%s: base on carrier %u not found", name, (unsigned)tx->carrier);
            continue;
        }
        anchor_error = sim_phase_error(b.frame_anchor_ticks, st->anchor_phase[t]);
        offset_error = fabs((double)b.freq_offset_hz - sim_expected_offset(cfg, tx));
        printf("  %s: carrier %u slot %2u: confirmed after %3u captures, SN %2u, CN %u, anchor error %u ticks, "
               "offset %7ld Hz (error %.0f)\n",
               name, (unsigned)tx->carrier, (unsigned)tx->slot, (unsigned)st->confirmed_after[t],
               (unsigned)b.static_info.slot_number, (unsigned)b.static_info.carrier_number,
               (unsigned)anchor_error, (long)b.freq_offset_hz, offset_error);
        CHECK(b.confirmed != 0u, "%s: carrier %u not confirmed", name, (unsigned)tx->carrier);
        CHECK(b.carrier_mask == (1u << tx->carrier), "%s: carrier mask 0x%02X", name, (unsigned)b.carrier_mask);
        CHECK(b.has_static != 0u && b.static_info.slot_number == tx->slot &&
                  b.static_info.carrier_number == DECT_CARRIER_NUMBER_BASE + tx->carrier,
              "%s: carrier %u static information", name, (unsigned)tx->carrier);
        CHECK(b.has_anchor != 0u && st->anchor_known[t] != 0u && anchor_error <= 16u, "%s: carrier %u anchor",
              name, (unsigned)tx->carrier);
        CHECK(offset_error <= 20000.0, "%s: carrier %u offset", name, (unsigned)tx->carrier);
    }
    CHECK(dect_tracker_count(&sim.tracker, &bases) == DECT_OK && bases == expected_bases, "%s: %u bases", name,
          (unsigned)bases);
    CHECK(dect_tracker_stats(&sim.tracker, &ts) == DECT_OK, "%s: stats", name);
    CHECK(ts.inverted_spectrum == 0u, "%s: inverted spectrum", name);
    CHECK(st->unexplained == 0u, "%s: %u packets that nothing sent", name, (unsigned)st->unexplained);
}

static void run(const char *name, const sim_config_t *cfg, uint32_t captures, double least_decoded)
{
    sim_stats_t st;

    CHECK(sim_run(&sim, cfg, captures, &st) == DECT_OK, "%s: run", name);
    printf("%s: %u captures, %u packets on air, %u decoded, %u reports, %u bad CRC\n", name, (unsigned)st.captures,
           (unsigned)st.on_air, (unsigned)st.decoded, (unsigned)st.reports, (unsigned)st.bad_crc);
    CHECK(st.on_air > 0u && (double)st.decoded >= least_decoded * (double)st.on_air, "%s: decoded %u of %u", name,
          (unsigned)st.decoded, (unsigned)st.on_air);
    check_bases(name, cfg, &st);
}

static void gate_g2(void)
{
    sim_config_t cfg = {pair, 2, 0.0, 0, 0.0, 0.0, 0.0, 0.0, 0.0, 1};

    cfg.noise_sigma = dect_synth_noise_sigma(100.0, 20.0);
    run("G2", &cfg, 64, 0.98);
}

static void five_bases(void)
{
    /* noise: 20 dB Eb/N0 for the weakest base. DC offset and I/Q error as in gate P6. */
    sim_config_t cfg = {five, 6, 0.0, 0, 0.0, 40.0, -40.0, 1.0, 5.0, 2};

    cfg.noise_sigma = dect_synth_noise_sigma(60.0, 20.0);
    run("five", &cfg, 128, 0.90);
    cfg.crystal_ppm = 20.0;
    cfg.seed = 3;
    run("five +20 ppm, uncorrected", &cfg, 128, 0.90);
    cfg.crystal_ppm = -40.0;
    cfg.corr_ppb = -40000;
    cfg.seed = 4;
    run("five -40 ppm, corrected", &cfg, 128, 0.90);
}

static void noise_only(void)
{
    static const double sigma[3] = {2.0, 40.0, 150.0};

    for (uint32_t i = 0; i < 3u; i++) {
        const sim_config_t cfg = {NULL, 0, 0.0, 0, sigma[i], 40.0, -40.0, 1.0, 5.0, 100u + i};
        sim_stats_t st;
        dect_tracker_stats_t ts;
        size_t bases = 1;

        CHECK(sim_run(&sim, &cfg, 64, &st) == DECT_OK, "noise run");
        CHECK(dect_tracker_count(&sim.tracker, &bases) == DECT_OK && bases == 0u, "noise: %u bases",
              (unsigned)bases);
        CHECK(dect_tracker_stats(&sim.tracker, &ts) == DECT_OK && ts.crc_good == 0u, "noise: a CRC-good packet");
        printf("noise sigma %.0f: %u captures, %u reports (all bad CRC: %s), %u bases\n", sigma[i],
               (unsigned)st.captures, (unsigned)st.reports, st.reports == st.bad_crc ? "yes" : "no",
               (unsigned)bases);
    }
}

/* The windows the firmware's export keeps: CRC-good packets and unexplained energy (privacy_windows()). */
static size_t export_windows(dect_window_t *windows, dect_burst_t *good, size_t *good_count)
{
    size_t n = 0;
    size_t count = 0;
    dect_status_t rc;

    for (size_t i = 0; i < sim.burst_count; i++) {
        dect_afield_t a;

        if (dect_mac_parse(sim.bursts[i].afield, &a) == DECT_OK) {
            good[n++] = sim.bursts[i];
        }
    }
    rc = dect_mask_windows(&sim.capture, good, n, windows, DECT_MASK_WINDOWS_MAX, &count);
    CHECK(rc == DECT_OK, "mask windows: %d", (int)rc);
    *good_count = n;
    return count;
}

/*
 * Over 64 captures of one base and handset (no two packets overlap in time): every exported sample lies within a
 * packet's preamble, S and A fields, or the two symbols after a decoded one; and the exported capture decodes
 * every packet the raw one did. With decoder_blind the mask is told of no packet, so only its energy windows
 * remain: then nothing from the B field (symbol 96 on) may be exported at all.
 */
static void masked(const char *name, double ebn0_db, uint32_t seed, int decoder_blind)
{
    static uint32_t out[DECT_SPAN_SAMPLES];
    static dect_phy_t phy;
    static const dect_phy_config_t phy_config = {0x1F, DECT_PHY_SYNC_ERRORS_DEFAULT};
    sim_config_t cfg = {pair, 2, 0.0, 0, 0.0, 0.0, 0.0, 0.0, 0.0, 0};
    dect_window_t windows[DECT_MASK_WINDOWS_MAX];
    dect_burst_t good[SIM_BURSTS_MAX];
    dect_burst_t again[SIM_BURSTS_MAX];
    sim_stats_t st;
    uint32_t outside = 0;
    uint32_t lost = 0;
    uint32_t checked = 0;
    uint32_t kept = 0;
    const int failed_before = failures;

    cfg.noise_sigma = dect_synth_noise_sigma(100.0, ebn0_db);
    cfg.seed = seed;
    memset(&st, 0, sizeof st);
    CHECK(sim_init(&sim, &cfg) == DECT_OK, "%s: init", name);
    CHECK(dect_phy_init(&phy, &phy_config) == DECT_OK, "%s: phy", name);
    for (uint32_t c = 0; c < 64u && failures == failed_before; c++) {
        dect_synth_burst_t tx[SIM_AIR_MAX];
        sim_air_t air[SIM_AIR_MAX];
        dect_capture_t copy;
        size_t n_air;
        size_t n_good = 0;
        size_t n_windows;
        size_t n_again = 0;

        CHECK(sim_step(&sim, &cfg, &st) == DECT_OK, "%s: step", name);
        n_windows = export_windows(windows, good, &n_good);
        if (decoder_blind) {
            n_good = 0;
            CHECK(dect_mask_windows(&sim.capture, NULL, 0, windows, DECT_MASK_WINDOWS_MAX, &n_windows) == DECT_OK,
                  "%s: blind windows", name);
        }
        CHECK(dect_mask_read(&sim.capture, windows, n_windows, 0, DECT_SPAN_SAMPLES, out) == DECT_OK, "%s: read",
              name);
        n_air = sim_air(&cfg, sim.first, DECT_SPAN_SAMPLES, tx, air);
        for (uint32_t i = 0; i < DECT_SPAN_SAMPLES; i++) {
            const double at = (double)sim.first + (double)i;
            int inside = 0;

            if (out[i] == 0u) {
                continue;
            }
            kept++;
            for (size_t k = 0; k < n_air && !inside; k++) {
                inside = at >= air[k].p0 - 400.0 && at < air[k].p0 + (decoder_blind ? 1334.0 : 1363.0);
            }
            outside += !inside;
        }
        memset(&copy, 0, sizeof copy);
        copy.seg[0].words = out;
        copy.seg[0].count = DECT_SPAN_SAMPLES;
        copy.segs = 1;
        CHECK(dect_phy_process(&phy, &copy, again, SIM_BURSTS_MAX, &n_again) == DECT_OK, "%s: phy again", name);
        for (size_t i = 0; i < n_good; i++) {
            int found = 0;

            checked++;
            for (size_t k = 0; k < n_again && !found; k++) {
                found = again[k].carrier == good[i].carrier &&
                        memcmp(again[k].afield, good[i].afield, DECT_AFIELD_BYTES) == 0;
            }
            lost += !found;
        }
    }
    printf("%s: %u samples exported, %u outside a preamble/S/A, %u of %u decoded packets lost by masking\n", name,
           (unsigned)kept, (unsigned)outside, (unsigned)lost, (unsigned)checked);
    CHECK(kept > 0u && (decoder_blind || checked > 0u), "%s: nothing exported", name);
    CHECK(outside == 0u, "%s: exported samples outside", name);
    CHECK(lost == 0u, "%s: masking lost packets", name);
}

/* e2e_air.iq: frames 0..17 (frame 8 carries the static information) of the five-base world. */
static void write_air(const char *path, const sim_tx_t *tx, uint32_t tx_count, double sigma, uint32_t frames)
{
    static uint32_t words[DECT_FRAME_TICKS];
    sim_config_t cfg = {NULL, 0, 0.0, 0, 0.0, 0.0, 0.0, 0.0, 0.0, 7};
    FILE *file = fopen(path, "wb");

    CHECK(file != NULL, "cannot write %s", path);
    if (file == NULL) {
        return;
    }
    cfg.tx = tx;
    cfg.tx_count = tx_count;
    cfg.noise_sigma = sigma;
    for (uint32_t f = 0; f < frames; f++) {
        dect_synth_burst_t bursts[SIM_AIR_MAX];
        sim_air_t air[SIM_AIR_MAX];
        dect_synth_channel_t channel;
        const int64_t first = (int64_t)f * DECT_FRAME_TICKS;
        const size_t n = sim_air(&cfg, first, DECT_FRAME_TICKS, bursts, air);

        sim_channel(&cfg, &channel);
        CHECK(dect_synth_render(&channel, bursts, n, first, words, DECT_FRAME_TICKS) == DECT_OK, "render %s", path);
        for (uint32_t i = 0; i < DECT_FRAME_TICKS; i++) {
            const uint8_t le[4] = {(uint8_t)words[i], (uint8_t)(words[i] >> 8), (uint8_t)(words[i] >> 16),
                                   (uint8_t)(words[i] >> 24)};

            CHECK(fwrite(le, 1, sizeof le, file) == sizeof le, "write %s", path);
        }
    }
    CHECK(fclose(file) == 0, "close %s", path);
}

/* e2e_export.log: the first capture in which the G2 base is heard, masked and printed as app_main.c does. */
static void write_export(const char *path)
{
    static uint32_t out[DECT_SPAN_SAMPLES];
    sim_config_t cfg = {pair, 2, 0.0, 0, 0.0, 0.0, 0.0, 0.0, 0.0, 9};
    dect_window_t windows[DECT_MASK_WINDOWS_MAX];
    dect_burst_t good[SIM_BURSTS_MAX];
    char line[DECT_EXPORT_LINE_MAX];
    sim_stats_t st;
    size_t n_good = 0;
    size_t n_windows = 0;
    uint32_t crc = 0;
    int from_base = 0;
    FILE *file;

    cfg.noise_sigma = dect_synth_noise_sigma(100.0, 20.0);
    memset(&st, 0, sizeof st);
    CHECK(sim_init(&sim, &cfg) == DECT_OK, "export: init");
    for (uint32_t c = 0; c < 8u && !from_base; c++) {
        CHECK(sim_step(&sim, &cfg, &st) == DECT_OK, "export: step");
        n_windows = export_windows(windows, good, &n_good);
        for (size_t i = 0; i < n_good; i++) {
            from_base |= good[i].direction == (uint8_t)DECT_DIR_FP;
        }
    }
    CHECK(from_base, "export: the base was not heard");
    CHECK(dect_mask_read(&sim.capture, windows, n_windows, 0, DECT_SPAN_SAMPLES, out) == DECT_OK, "export: read");

    file = fopen(path, "wb");
    CHECK(file != NULL, "cannot write %s", path);
    if (file == NULL) {
        return;
    }
    CHECK(dect_export_header(line, sizeof line, DECT_SPAN_SAMPLES) == DECT_OK, "export header");
    (void)fputs("dect> export\r\n", file);
    (void)fputs(line, file);
    for (uint32_t first = 0; first < DECT_SPAN_SAMPLES; first += DECT_EXPORT_WORDS_PER_LINE) {
        crc = dect_export_crc32_words(crc, out + first, DECT_EXPORT_WORDS_PER_LINE);
        CHECK(dect_export_data(line, sizeof line, first, out + first, DECT_EXPORT_WORDS_PER_LINE) == DECT_OK,
              "export data");
        (void)fputs(line, file);
    }
    CHECK(dect_export_end(line, sizeof line, crc) == DECT_OK, "export end");
    (void)fputs(line, file);
    CHECK(fclose(file) == 0, "close %s", path);
}

int main(void)
{
    gate_g2();
    five_bases();
    noise_only();
    masked("mask at 20 dB", 20.0, 5, 0);
    masked("mask at 10 dB", 10.0, 6, 0);
    masked("mask, energy only, 20 dB", 20.0, 8, 1);
    masked("mask, energy only, 30 dB", 30.0, 10, 1);
    write_air("e2e_air.iq", five, 6, dect_synth_noise_sigma(60.0, 20.0), 18);
    write_air("e2e_noise.iq", NULL, 0, 40.0, 4);
    write_export("e2e_export.log");

    printf("dect_e2e_test: %d failure(s)\n", failures);
    return failures != 0;
}
