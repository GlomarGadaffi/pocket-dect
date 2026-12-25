/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Capture scheduler (dect_sched.h). All starts are kept as whole frame ticks since the epoch and converted to CPU
 * cycles only on output, so no rounding accumulates from one capture to the next.
 */
#include <stdbool.h>
#include <string.h>

#include "dect_sched.h"

#define SCHED_MAGIC 0x44534348u /* "DSCH" */
#define BILLION 1000000000ull
/* About 2000 years of cycles at 240 MHz; keeps every sum below far from overflow. */
#define REL_CYCLES_MAX (UINT64_MAX / 4u)

typedef struct {
    uint32_t magic;
    int32_t xtal_ppb;
    uint64_t epoch;
    uint64_t last_ticks; /* previous sweep start */
    uint32_t has_last;
    uint32_t phase;      /* phase of last_ticks */
} sched_state_t;

_Static_assert(sizeof(sched_state_t) <= sizeof(dect_sched_t), "dect_sched_t is too small");

static dect_status_t load(const dect_sched_t *sched, sched_state_t *st)
{
    memcpy(st, sched->opaque, sizeof(*st));
    return st->magic == SCHED_MAGIC ? DECT_OK : DECT_E_STATE;
}

/* Cycles in 1e9 frame ticks: 15e9 corrected for the crystal (at most 15.00075e9). */
static uint64_t cycles_per_gigatick(const sched_state_t *st)
{
    return (uint64_t)DECT_SCHED_CYCLES_PER_TICK * (uint64_t)((int64_t)BILLION + st->xtal_ppb);
}

/* floor(cycles / cycles-per-tick). The remainder is below 1.501e10, so the product fits in 64 bits. */
static uint64_t ticks_floor(const sched_state_t *st, uint64_t cycles)
{
    const uint64_t den = cycles_per_gigatick(st);

    return (cycles / den) * BILLION + ((cycles % den) * BILLION) / den;
}

/* ceil(ticks * cycles-per-tick): the first cycle that reads back as `ticks`. */
static uint64_t cycles_ceil(const sched_state_t *st, uint64_t ticks)
{
    const uint64_t num = cycles_per_gigatick(st);

    return (ticks / BILLION) * num + ((ticks % BILLION) * num + (BILLION - 1u)) / BILLION;
}

/* The first whole tick whose start cycle is at or after `cycles`. */
static uint64_t ticks_at_or_after(const sched_state_t *st, uint64_t cycles)
{
    uint64_t ticks = ticks_floor(st, cycles);

    if (cycles_ceil(st, ticks) < cycles) {
        ticks++;
    }
    return ticks;
}

/* Earliest acceptable start in ticks. DECT_E_ARG if now is before the epoch or absurdly far after it. */
static dect_status_t earliest(const sched_state_t *st, uint64_t now_cycles, uint32_t lead_cycles, uint64_t *ticks)
{
    if (now_cycles < st->epoch || now_cycles - st->epoch > REL_CYCLES_MAX) {
        return DECT_E_ARG;
    }
    *ticks = ticks_at_or_after(st, now_cycles - st->epoch + lead_cycles);
    return DECT_OK;
}

/* The first time >= from that lies `phase` ticks into a frame. */
static uint64_t next_in_frame(uint64_t from, uint32_t phase)
{
    uint64_t t = from - (from % DECT_FRAME_TICKS) + phase;

    if (t < from) {
        t += DECT_FRAME_TICKS;
    }
    return t;
}

dect_status_t dect_sched_init(dect_sched_t *sched, uint64_t epoch_cycles, int32_t xtal_ppb)
{
    sched_state_t st;

    if (sched == NULL || xtal_ppb > DECT_SCHED_XTAL_MAX_PPB || xtal_ppb < -DECT_SCHED_XTAL_MAX_PPB) {
        return DECT_E_ARG;
    }
    memset(&st, 0, sizeof(st));
    st.magic = SCHED_MAGIC;
    st.xtal_ppb = xtal_ppb;
    st.epoch = epoch_cycles;
    memset(sched, 0, sizeof(*sched));
    memcpy(sched->opaque, &st, sizeof(st));
    return DECT_OK;
}

dect_status_t dect_sched_next(dect_sched_t *sched, uint64_t now_cycles, uint32_t lead_cycles,
                              dect_sched_plan_t *plan)
{
    sched_state_t st;
    uint64_t from = 0;
    uint64_t start;
    dect_status_t rc;

    if (sched == NULL || plan == NULL) {
        return DECT_E_ARG;
    }
    rc = load(sched, &st);
    if (rc != DECT_OK) {
        return rc;
    }
    rc = earliest(&st, now_cycles, lead_cycles, &from);
    if (rc != DECT_OK) {
        return rc;
    }
    if (st.has_last == 0u) {
        start = next_in_frame(from, 0u);
        st.phase = 0u;
    } else {
        /* previous + (k + 1/4) frames, smallest k >= 1 that is late enough */
        start = st.last_ticks + DECT_SCHED_PHASE_TICKS + DECT_FRAME_TICKS;
        if (start < from) {
            start += ((from - start + DECT_FRAME_TICKS - 1u) / DECT_FRAME_TICKS) * DECT_FRAME_TICKS;
        }
        st.phase = (st.phase + 1u) % DECT_SCHED_PHASES;
    }
    st.last_ticks = start;
    st.has_last = 1u;
    memcpy(sched->opaque, &st, sizeof(st));
    plan->at_cycles = st.epoch + cycles_ceil(&st, start);
    plan->phase = (uint8_t)st.phase;
    return DECT_OK;
}

dect_status_t dect_sched_next_at(const dect_sched_t *sched, uint64_t now_cycles, uint32_t lead_cycles,
                                 uint32_t frame_phase_ticks, dect_sched_plan_t *plan)
{
    sched_state_t st;
    uint64_t from = 0;
    dect_status_t rc;

    if (sched == NULL || plan == NULL || frame_phase_ticks >= DECT_FRAME_TICKS) {
        return DECT_E_ARG;
    }
    rc = load(sched, &st);
    if (rc != DECT_OK) {
        return rc;
    }
    rc = earliest(&st, now_cycles, lead_cycles, &from);
    if (rc != DECT_OK) {
        return rc;
    }
    plan->at_cycles = st.epoch + cycles_ceil(&st, next_in_frame(from, frame_phase_ticks));
    plan->phase = 0u;
    return DECT_OK;
}

dect_status_t dect_sched_time(const dect_sched_t *sched, uint64_t t0_cycles, int32_t sample,
                              uint64_t *ticks)
{
    sched_state_t st;
    int64_t shift;
    uint64_t rel;
    dect_status_t rc;

    if (sched == NULL || ticks == NULL) {
        return DECT_E_ARG;
    }
    rc = load(sched, &st);
    if (rc != DECT_OK) {
        return rc;
    }
    /* The sample clock and the CPU clock come from the same crystal: a sample is 15 cycles exactly. */
    shift = (int64_t)sample * (int64_t)DECT_SCHED_CYCLES_PER_TICK;
    if (t0_cycles >= st.epoch) {
        rel = t0_cycles - st.epoch;
        if (rel > REL_CYCLES_MAX || (shift < 0 && (uint64_t)(-shift) > rel)) {
            return DECT_E_ARG;
        }
        rel = shift < 0 ? rel - (uint64_t)(-shift) : rel + (uint64_t)shift;
    } else {
        const uint64_t gap = st.epoch - t0_cycles;

        if (shift < 0 || (uint64_t)shift < gap) {
            return DECT_E_ARG;
        }
        rel = (uint64_t)shift - gap;
    }
    *ticks = ticks_floor(&st, rel);
    return DECT_OK;
}
