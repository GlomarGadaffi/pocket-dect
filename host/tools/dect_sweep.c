/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Sweeps of the simulated receive chain over signal to noise ratio and crystal error. Prints docs/RESULTS.md:
 *
 *   build-host/dect_sweep > docs/RESULTS.md
 *
 * The simulation is host/tests/e2e_sim.h; every number is from it and none is from hardware. Seeds are fixed, so
 * a run repeats exactly on one compiler and maths library.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dect_mask.h"
#include "dect_phy.h"
#include "dect_sched.h"
#include "dect_synth.h"
#include "dect_tracker.h"
#include "../tests/e2e_sim.h"

#define RUNS 10u
#define CAPTURES 64u
#define BASE_CAPTURES 128u
#define CYCLES_PER_SECOND 240000000.0

static sim_t sim;

static const sim_tx_t pair[2] = {
    {{0x00, 0x4E, 0xB4, 0xBD, 0x50}, 0, 3, 2, 0.0, 30000.0, 0.0, 100.0},
    {{0x00, 0x4E, 0xB4, 0xBD, 0x50}, 1, 3, 14, 0.0, -25000.0, 0.0, 100.0},
};

/* As in dect_e2e_test. */
static const sim_tx_t five[6] = {
    {{0x00, 0x4E, 0xB4, 0xBD, 0x50}, 0, 0, 2, 0.0, 20000.0, 0.0, 100.0},
    {{0x01, 0x23, 0x45, 0x67, 0x88}, 0, 2, 5, 37777.0, -35000.0, 0.0, 200.0},
    {{0x02, 0x9A, 0xBC, 0xDE, 0xF0}, 0, 4, 9, 101003.0, 45000.0, 5.0, 60.0},
    {{0x00, 0x11, 0x22, 0x33, 0x40}, 0, 1, 2, 0.0, -15000.0, -5.0, 130.0},
    {{0x03, 0x55, 0x66, 0x77, 0x99}, 0, 3, 11, 150500.0, 5000.0, 0.0, 100.0},
    {{0x00, 0x4E, 0xB4, 0xBD, 0x50}, 1, 0, 14, 0.0, -10000.0, 0.0, 100.0},
};

static void die(const char *what)
{
    fprintf(stderr, "dect_sweep: %s failed\n", what);
    exit(1);
}

static double percent(uint32_t part, uint32_t whole)
{
    return whole == 0u ? 0.0 : 100.0 * (double)part / (double)whole;
}

static void snr_sweep(void)
{
    static const double ebn0[] = {6.0, 8.0, 9.0, 10.0, 11.0, 12.0, 13.0, 14.0, 16.0, 18.0, 20.0};

    printf("## Signal to noise ratio\n\n");
    printf("One base (slot 2, carrier 26, +30 kHz) and its handset (slot 14, -25 kHz), amplitude 100 LSB, white\n"
           "noise, no DC or I/Q error, no crystal error. %u independent runs of %u captures per row.\n\n",
           (unsigned)RUNS, (unsigned)CAPTURES);
    printf("| Eb/N0 (dB) | Packets on air | Decoded | Runs with base confirmed | Seconds to confirm, mean (worst) "
           "| Runs with static info | False CRC-good |\n");
    printf("|---|---|---|---|---|---|---|\n");
    for (size_t p = 0; p < sizeof ebn0 / sizeof ebn0[0]; p++) {
        uint32_t on_air = 0;
        uint32_t decoded = 0;
        uint32_t confirmed = 0;
        uint32_t with_static = 0;
        uint32_t unexplained = 0;
        double seconds_sum = 0.0;
        double seconds_worst = 0.0;

        for (uint32_t r = 0; r < RUNS; r++) {
            sim_config_t cfg = {pair, 2, 0.0, 0, 0.0, 0.0, 0.0, 0.0, 0.0, 0};
            sim_stats_t st;
            dect_base_t base;
            int done = 0;

            cfg.noise_sigma = dect_synth_noise_sigma(100.0, ebn0[p]);
            cfg.seed = 1000u + (uint32_t)p * 100u + r;
            if (sim_init(&sim, &cfg) != DECT_OK) {
                die("init");
            }
            memset(&st, 0, sizeof st);
            for (uint32_t c = 0; c < CAPTURES; c++) {
                if (sim_step(&sim, &cfg, &st) != DECT_OK) {
                    die("step");
                }
                if (!done && st.confirmed_after[0] != 0u) {
                    const double seconds = (double)sim.now / CYCLES_PER_SECOND;

                    done = 1;
                    seconds_sum += seconds;
                    seconds_worst = seconds > seconds_worst ? seconds : seconds_worst;
                }
            }
            on_air += st.on_air;
            decoded += st.decoded;
            unexplained += st.unexplained;
            confirmed += done ? 1u : 0u;
            if (sim_find(&sim, pair[0].rfpi, &base) && base.has_static != 0u) {
                with_static++;
            }
        }
        printf("| %.0f | %u | %.1f %% | %u/%u | ", ebn0[p], (unsigned)on_air, percent(decoded, on_air),
               (unsigned)confirmed, (unsigned)RUNS);
        if (confirmed != 0u) {
            printf("%.1f (%.1f)", seconds_sum / (double)confirmed, seconds_worst);
        } else {
            printf("never");
        }
        printf(" | %u/%u | %u |\n", (unsigned)with_static, (unsigned)RUNS, (unsigned)unexplained);
    }
    printf("\n");
}

static void crystal_row(double ppm, int corrected, uint32_t seed)
{
    sim_config_t cfg = {five, 6, 0.0, 0, 0.0, 40.0, -40.0, 1.0, 5.0, 0};
    sim_stats_t st;
    uint32_t confirmed = 0;
    uint32_t with_static = 0;
    uint32_t wrong_static = 0;
    uint32_t anchored = 0;
    double worst_offset = 0.0;
    double mean_shift = 0.0;

    cfg.noise_sigma = dect_synth_noise_sigma(60.0, 20.0);
    cfg.crystal_ppm = ppm;
    cfg.corr_ppb = corrected ? (int32_t)(ppm * 1000.0) : 0;
    cfg.seed = seed;
    if (sim_run(&sim, &cfg, BASE_CAPTURES, &st) != DECT_OK) {
        die("run");
    }
    for (uint32_t t = 0; t < cfg.tx_count; t++) {
        const sim_tx_t *tx = &five[t];
        dect_base_t b;
        double error;

        if (tx->handset != 0u || !sim_find(&sim, tx->rfpi, &b)) {
            continue;
        }
        confirmed += b.confirmed != 0u ? 1u : 0u;
        if (b.has_static != 0u) {
            if (b.static_info.slot_number == tx->slot &&
                b.static_info.carrier_number == DECT_CARRIER_NUMBER_BASE + tx->carrier) {
                with_static++;
            } else {
                wrong_static++;
            }
        }
        if (b.has_anchor != 0u && st.anchor_known[t] != 0u &&
            sim_phase_error(b.frame_anchor_ticks, st.anchor_phase[t]) <= 16u) {
            anchored++;
        }
        error = fabs((double)b.freq_offset_hz - sim_expected_offset(&cfg, tx));
        worst_offset = error > worst_offset ? error : worst_offset;
        mean_shift += ((double)b.freq_offset_hz - tx->freq_hz) / 5.0;
    }
    printf("| %+.0f | %s | %u | %.1f %% | %u/5 | %u/5 | %u | %u/5 | ", ppm, corrected ? "yes" : "no",
           (unsigned)st.on_air, percent(st.decoded, st.on_air), (unsigned)confirmed, (unsigned)with_static,
           (unsigned)wrong_static, (unsigned)anchored);
    if (confirmed != 0u) {
        printf("%+.1f | %.1f |", mean_shift / 1000.0, worst_offset / 1000.0);
    } else {
        printf("- | - |");
    }
    printf(" %u |\n", (unsigned)st.unexplained);
}

static void crystal_sweep(void)
{
    static const double ppm[] = {0.0,   10.0,  -10.0,  20.0,  -20.0,  40.0,  -40.0, 60.0,
                                 -60.0, 100.0, -100.0, 150.0, -150.0, 200.0, -200.0};

    printf("## Crystal error\n\n");
    printf("Five unsynchronised bases, one on each carrier, within 35..45 kHz of nominal, and one handset. Levels\n"
           "span 10.5 dB; the weakest is at 20 dB Eb/N0. DC offset (40, -40) LSB, I/Q error 1 dB and 5 degrees.\n"
           "%u captures per row, one run. A crystal error e moves the local oscillator, the sample clock and the\n"
           "capture timer together. \"Corrected\" means the receiver was told e exactly.\n\n",
           (unsigned)BASE_CAPTURES);
    printf("| Crystal (ppm) | Corrected | Packets on air | Decoded | Bases confirmed | Slot and carrier number right "
           "| Slot or carrier number wrong | Frame anchor within 16 ticks | Mean reported offset shift (kHz) | Worst offset error (kHz) "
           "| False CRC-good |\n");
    printf("|---|---|---|---|---|---|---|---|---|---|---|\n");
    for (size_t p = 0; p < sizeof ppm / sizeof ppm[0]; p++) {
        crystal_row(ppm[p], 0, 2000u + (uint32_t)p);
    }
    crystal_row(20.0, 1, 2100u);
    crystal_row(-20.0, 1, 2101u);
    crystal_row(50.0, 1, 2102u);
    crystal_row(-50.0, 1, 2103u);
    printf("\nA static (Qt) message carries no identity. The tracker gives it to the base whose latest identity it\n"
           "heard on the same carrier at the same place in the frame, within 20 us. With one processing pass per\n"
           "capture, the clocks drift apart by more than that between sightings when the crystal is far off. The\n"
           "identity is still found, but the slot information is then missing. No row above gave a base another's\n"
           "numbers; the simulated bases are each on their own carrier, and two bases sharing one could still be\n"
           "confused. Store the board's crystal correction with `xtal set` before relying on slot numbers.\n");
}

int main(void)
{
    printf("# Simulated results\n\n");
    printf("**Everything here is simulated on a PC. Nothing was received by a board.** Generated by\n"
           "`host/tools/dect_sweep.c`; do not edit by hand.\n\n");
    printf("The chain is the code the firmware would run (`dect_sched`, `dect_phy`, `dect_mac`, the tracker), fed by\n"
           "`dect_synth` through `host/tests/e2e_sim.h`: captures of %u samples at the scheduler's times, laid out\n"
           "in three ring banks with late bank switches, %u ms of assumed processing between captures.\n\n",
           (unsigned)DECT_SPAN_SAMPLES, (unsigned)(SIM_PROCESSING_CYCLES / 240000u));
    printf("Not modelled: the radio's analog filter and images, multipath and fading, phase noise, gain setting,\n"
           "interference from other services, and how a real transmitter's GFSK differs from the generator's.\n"
           "Sensitivity on the air will be worse than these rows; by how much is unknown.\n\n");
    snr_sweep();
    crystal_sweep();
    return ferror(stdout) != 0 ? 1 : 0;
}
