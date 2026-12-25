/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Capture scheduler: cover all of a 10 ms frame with time-shifted span captures. Frozen interface.
 * Portable C11, integer arithmetic, no heap. Owned by one task; no locking inside.
 *
 * "cycles" are the 64-bit CPU cycle count at 240 MHz (nominal). xtal_ppb is the board's crystal
 * correction with esp_sdr's sign (positive: the crystal runs fast), so one true DECT frame lasts
 * 2400000 * (1 + xtal_ppb / 1e9) cycles.
 */
#ifndef DECT_SCHED_H
#define DECT_SCHED_H

#include "dect_common.h"

#define DECT_SCHED_CYCLES_PER_TICK 15u /* 240 MHz / 16 MS/s */
#define DECT_SCHED_PHASES 4u           /* 0, 2.5, 5 and 7.5 ms into the frame */
#define DECT_SCHED_PHASE_TICKS (DECT_FRAME_TICKS / DECT_SCHED_PHASES)
#define DECT_SCHED_XTAL_MAX_PPB 50000

#define DECT_SCHED_STATE_BYTES 64u

typedef struct {
    uint64_t opaque[DECT_SCHED_STATE_BYTES / 8u];
} dect_sched_t;

typedef struct {
    uint64_t at_cycles; /* start the capture when the cycle counter reaches this */
    uint8_t phase;      /* 0..3 for dect_sched_next, 0 for dect_sched_next_at */
} dect_sched_plan_t;

/* epoch_cycles is tick 0. DECT_E_ARG: NULL or |xtal_ppb| > DECT_SCHED_XTAL_MAX_PPB. */
dect_status_t dect_sched_init(dect_sched_t *sched, uint64_t epoch_cycles, int32_t xtal_ppb);

/*
 * Next sweep capture, at or after now_cycles + lead_cycles. The first call returns a phase 0 start.
 * Each later call returns the previous start plus (k + 1/4) frames with the smallest k >= 1 that is
 * late enough, so phases cycle 0,1,2,3 and, for a steady processing time, every phase visits all
 * 16 frames of a multiframe.
 * DECT_E_ARG: NULL, or now_cycles before the epoch. DECT_E_STATE: not initialised.
 */
dect_status_t dect_sched_next(dect_sched_t *sched, uint64_t now_cycles, uint32_t lead_cycles,
                              dect_sched_plan_t *plan);

/* Watch mode: the first start at or after now + lead whose time modulo DECT_FRAME_TICKS equals
 * frame_phase_ticks (< DECT_FRAME_TICKS). Does not disturb the sweep sequence. */
dect_status_t dect_sched_next_at(const dect_sched_t *sched, uint64_t now_cycles, uint32_t lead_cycles,
                                 uint32_t frame_phase_ticks, dect_sched_plan_t *plan);

/* Time in DECT frame ticks of capture sample `sample` (may be negative) of a capture whose first
 * sample was taken at t0_cycles: the crystal correction is applied. DECT_E_ARG if the result would
 * be before the epoch. */
dect_status_t dect_sched_time(const dect_sched_t *sched, uint64_t t0_cycles, int32_t sample,
                              uint64_t *ticks);

#endif /* DECT_SCHED_H */
