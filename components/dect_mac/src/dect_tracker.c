/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Slot and frame tracker and the table of bases seen (dect_tracker.h). No heap, no recursion, no
 * globals: all state lives in the caller's dect_tracker_t.
 *
 * Captures are time-shifted against the 10 ms frame, so packets are related by their time modulo
 * DECT_FRAME_TICKS (their "phase"), not by the capture they arrived in.
 *
 * Counters: every packet passed to dect_tracker_add counts in `observations` and then in exactly one
 * of `duplicates`, `crc_bad` or `crc_good`.
 *
 * A held QT leaves the list by being applied or by newer ones pushing it out; once it is older than
 * DECT_TRACKER_QT_HOLD_TICKS against an identity it can no longer be applied to it.
 *
 * Duplicate removal compares every pair in a batch, so its cost grows with the square of the batch
 * size. A batch is one capture's packets (tens at most).
 */
#include <string.h>

#include "dect_tracker.h"

#define TRACKER_MAGIC 0x44545231u
#define PENDING_MAX 16u
#define NO_BASE DECT_TRACKER_BASES_MAX
/* QT slot numbers 12..15 are reserved (EN 300 175-3 table 7.5). */
#define SLOT_PAIRS 12u
/* Start position codes (table 7.6): S field at bit f0 or f240; the others are reserved. */
#define SP_FULL_SLOT 0u
#define SP_HALF_SLOT 2u

typedef struct {
    dect_base_t pub;
    uint64_t nt_ticks;   /* latest base NT: this is the base's slot position */
    uint64_t meas_ticks; /* packet that pub.freq_offset_hz and pub.power came from */
    uint64_t static_ticks;
    uint64_t ext_ticks;
    uint64_t multiframe_ticks;
    uint8_t nt_carrier; /* carrier of the latest base NT */
} entry_t;

typedef struct {
    uint64_t time_ticks;
    int32_t freq_offset_hz;
    uint32_t power;
    uint8_t carrier;
    uint8_t tail[DECT_TAIL_BYTES];
} pending_t;

typedef struct {
    uint32_t magic;
    uint32_t base_count;
    uint32_t pending_count;
    dect_tracker_stats_t stats;
    entry_t base[DECT_TRACKER_BASES_MAX];
    pending_t pending[PENDING_MAX]; /* oldest first */
} state_t;

_Static_assert(sizeof(state_t) <= sizeof(dect_tracker_t), "tracker state does not fit");
_Static_assert(_Alignof(state_t) <= _Alignof(dect_tracker_t), "tracker state is over-aligned");

static state_t *state_of(dect_tracker_t *tracker)
{
    return (state_t *)(void *)tracker->opaque;
}

static const state_t *const_state_of(const dect_tracker_t *tracker)
{
    return (const state_t *)(const void *)tracker->opaque;
}

static void bump(uint32_t *counter)
{
    if (*counter < UINT32_MAX) {
        (*counter)++;
    }
}

/* Distance between two times on the circle of one frame. */
static uint32_t phase_distance(uint64_t a, uint64_t b)
{
    uint32_t pa = (uint32_t)(a % DECT_FRAME_TICKS);
    uint32_t pb = (uint32_t)(b % DECT_FRAME_TICKS);
    uint32_t d = (pa >= pb) ? (pa - pb) : (pb - pa);

    return (d <= DECT_FRAME_TICKS - d) ? d : (DECT_FRAME_TICKS - d);
}

/* Non-zero if the two times are close enough for one to say something about the other's position. */
static int recent(uint64_t a, uint64_t b)
{
    return ((a >= b) ? (a - b) : (b - a)) <= DECT_TRACKER_QT_HOLD_TICKS;
}

static void see(entry_t *e, uint64_t time_ticks)
{
    if (time_ticks > e->pub.last_seen_ticks) {
        e->pub.last_seen_ticks = time_ticks;
    }
}

static void measure(entry_t *e, uint64_t time_ticks, int32_t freq_offset_hz, uint32_t power)
{
    e->meas_ticks = time_ticks;
    e->pub.freq_offset_hz = freq_offset_hz;
    e->pub.power = power;
}

/* Start of slot 0, modulo a frame, from a static message received at time_ticks. */
static void set_anchor(dect_base_t *base, const dect_qt_t *qt, uint64_t time_ticks)
{
    base->has_anchor = 0u;
    base->frame_anchor_ticks = 0u;
    if (qt->slot_number < SLOT_PAIRS &&
        (qt->start_position == SP_FULL_SLOT || qt->start_position == SP_HALF_SLOT)) {
        /* NR = 1: the base transmits in the other half frame, slot SN + 12 (table 7.4). */
        uint32_t slot = (uint32_t)qt->slot_number + ((uint32_t)qt->nr * SLOT_PAIRS);
        uint32_t half_slots = (2u * slot) + ((qt->start_position == SP_HALF_SLOT) ? 1u : 0u);
        /* At most 47 half slots, so this is below one frame. */
        uint32_t offset =
            ((half_slots * DECT_FRAME_TICKS) + DECT_SLOTS) / (2u * DECT_SLOTS);
        uint32_t phase = (uint32_t)(time_ticks % DECT_FRAME_TICKS);

        base->frame_anchor_ticks = (phase + DECT_FRAME_TICKS - offset) % DECT_FRAME_TICKS;
        base->has_anchor = 1u;
    }
}

/* Apply one QT to a base. Captures are not processed in time order, so an older message never
 * replaces a newer one of the same kind. */
static void apply_qt(entry_t *e, const pending_t *p)
{
    dect_qt_t qt;

    if (dect_mac_decode_qt(p->tail, &qt) != DECT_OK) {
        return;
    }
    bump(&e->pub.qt_count);
    see(e, p->time_ticks);
    if (p->time_ticks >= e->meas_ticks) {
        measure(e, p->time_ticks, p->freq_offset_hz, p->power);
    }
    switch (qt.kind) {
    case DECT_QT_STATIC:
        if (e->pub.has_static == 0u || p->time_ticks >= e->static_ticks) {
            e->pub.static_info = qt;
            e->pub.has_static = 1u;
            e->static_ticks = p->time_ticks;
            set_anchor(&e->pub, &qt, p->time_ticks);
        }
        break;
    case DECT_QT_EXT_CARRIERS:
        if (e->pub.has_ext == 0u || p->time_ticks >= e->ext_ticks) {
            e->pub.ext_info = qt;
            e->pub.has_ext = 1u;
            e->ext_ticks = p->time_ticks;
        }
        break;
    case DECT_QT_MULTIFRAME:
        if (e->pub.has_multiframe == 0u || p->time_ticks >= e->multiframe_ticks) {
            e->pub.multiframe = qt.multiframe;
            e->pub.has_multiframe = 1u;
            e->multiframe_ticks = p->time_ticks;
        }
        break;
    default:
        break;
    }
}

/* The base whose slot position the QT shares. Among several: same carrier first, then the closest
 * position, then the most recent. NO_BASE if none. */
static uint32_t match_qt(const state_t *st, const pending_t *p)
{
    uint32_t best = NO_BASE;
    uint32_t best_distance = 0u;
    uint32_t i;

    for (i = 0u; i < st->base_count; i++) {
        const entry_t *e = &st->base[i];
        uint32_t d;
        int better;

        if (e->pub.nt_from_base == 0u || !recent(p->time_ticks, e->nt_ticks)) {
            continue;
        }
        d = phase_distance(p->time_ticks, e->nt_ticks);
        if (d > DECT_TRACKER_PHASE_TOL_TICKS) {
            continue;
        }
        if (best == NO_BASE) {
            better = 1;
        } else {
            const entry_t *b = &st->base[best];
            int same = (e->nt_carrier == p->carrier);
            int best_same = (b->nt_carrier == p->carrier);

            if (same != best_same) {
                better = same;
            } else if (d != best_distance) {
                better = (d < best_distance);
            } else {
                better = (e->nt_ticks > b->nt_ticks);
            }
        }
        if (better) {
            best = i;
            best_distance = d;
        }
    }
    return best;
}

static void add_qt(state_t *st, const dect_obs_t *o, const uint8_t tail[DECT_TAIL_BYTES])
{
    pending_t p;
    uint32_t at;

    memset(&p, 0, sizeof p);
    p.time_ticks = o->time_ticks;
    p.freq_offset_hz = o->freq_offset_hz;
    p.power = o->power;
    p.carrier = o->carrier;
    memcpy(p.tail, tail, DECT_TAIL_BYTES);

    at = match_qt(st, &p);
    if (at != NO_BASE) {
        apply_qt(&st->base[at], &p);
        return;
    }
    if (st->pending_count == PENDING_MAX) {
        memmove(&st->pending[0], &st->pending[1], (PENDING_MAX - 1u) * sizeof st->pending[0]);
        st->pending_count--;
    }
    st->pending[st->pending_count] = p;
    st->pending_count++;
    bump(&st->stats.qt_unmatched);
}

/* Apply, oldest first, every held QT that shares the slot position of this base. */
static void apply_pending(state_t *st, entry_t *e)
{
    uint32_t kept = 0u;
    uint32_t i;

    for (i = 0u; i < st->pending_count; i++) {
        if (phase_distance(st->pending[i].time_ticks, e->nt_ticks) <= DECT_TRACKER_PHASE_TOL_TICKS &&
            recent(st->pending[i].time_ticks, e->nt_ticks)) {
            apply_qt(e, &st->pending[i]);
            if (st->stats.qt_unmatched > 0u) {
                st->stats.qt_unmatched--;
            }
        } else {
            st->pending[kept] = st->pending[i];
            kept++;
        }
    }
    st->pending_count = kept;
}

/* The entry for this RFPI, created if need be; NULL if the table has no room for it. */
static entry_t *entry_for(state_t *st, const uint8_t rfpi[DECT_RFPI_BYTES])
{
    uint32_t victim = NO_BASE;
    uint32_t i;
    entry_t *e;

    for (i = 0u; i < st->base_count; i++) {
        if (memcmp(st->base[i].pub.rfpi, rfpi, DECT_RFPI_BYTES) == 0) {
            return &st->base[i];
        }
    }
    if (st->base_count < DECT_TRACKER_BASES_MAX) {
        e = &st->base[st->base_count];
        st->base_count++;
    } else {
        for (i = 0u; i < DECT_TRACKER_BASES_MAX; i++) {
            if (st->base[i].pub.confirmed == 0u &&
                (victim == NO_BASE ||
                 st->base[i].pub.last_seen_ticks < st->base[victim].pub.last_seen_ticks)) {
                victim = i;
            }
        }
        if (victim == NO_BASE) {
            bump(&st->stats.table_full);
            return NULL;
        }
        bump(&st->stats.evicted);
        e = &st->base[victim];
    }
    memset(e, 0, sizeof *e);
    memcpy(e->pub.rfpi, rfpi, DECT_RFPI_BYTES);
    return e;
}

static void add_nt(state_t *st, const dect_obs_t *o, const uint8_t rfpi[DECT_RFPI_BYTES])
{
    entry_t *e = entry_for(st, rfpi);
    int first;

    if (e == NULL) {
        return;
    }
    see(e, o->time_ticks);
    if (o->direction == DECT_DIR_FP) {
        first = (e->pub.nt_from_base == 0u);
        bump(&e->pub.nt_from_base);
        e->pub.carrier_mask |= (uint8_t)(1u << o->carrier);
        if (first || o->time_ticks >= e->nt_ticks) {
            e->nt_ticks = o->time_ticks;
            e->nt_carrier = o->carrier;
        }
        /* The first packet from the base replaces anything measured on a handset. */
        if (first || o->time_ticks >= e->meas_ticks) {
            measure(e, o->time_ticks, o->freq_offset_hz, o->power);
        }
    } else {
        first = (e->pub.nt_from_handset == 0u);
        bump(&e->pub.nt_from_handset);
        if (e->pub.nt_from_base == 0u && (first || o->time_ticks >= e->meas_ticks)) {
            measure(e, o->time_ticks, o->freq_offset_hz, o->power);
        }
    }
    if ((uint64_t)e->pub.nt_from_base + e->pub.nt_from_handset >= DECT_TRACKER_CONFIRM_COUNT) {
        e->pub.confirmed = 1u;
    }
    if (o->direction == DECT_DIR_FP) {
        apply_pending(st, e);
    }
}

/* Non-zero if the batch holds a stronger copy of packet i (of equals, the first one wins). */
static int is_duplicate(const dect_obs_t *obs, size_t count, size_t i)
{
    size_t j;

    for (j = 0u; j < count; j++) {
        uint64_t a = obs[i].time_ticks;
        uint64_t b = obs[j].time_ticks;
        uint64_t apart = (a >= b) ? (a - b) : (b - a);

        if (j != i && apart <= DECT_TRACKER_DUP_TICKS &&
            (obs[j].power > obs[i].power || (obs[j].power == obs[i].power && j < i)) &&
            memcmp(obs[j].afield, obs[i].afield, DECT_AFIELD_BYTES) == 0) {
            return 1;
        }
    }
    return 0;
}

/* A handset S field on a base packet seen through a mirrored spectrum has every bit inverted. */
static int passes_inverted(const uint8_t afield[DECT_AFIELD_BYTES])
{
    uint8_t flipped[DECT_AFIELD_BYTES];
    dect_afield_t parsed;
    uint32_t i;

    for (i = 0u; i < DECT_AFIELD_BYTES; i++) {
        flipped[i] = (uint8_t)~afield[i];
    }
    return dect_mac_parse(flipped, &parsed) == DECT_OK;
}

dect_status_t dect_tracker_init(dect_tracker_t *tracker)
{
    if (tracker == NULL) {
        return DECT_E_ARG;
    }
    memset(tracker, 0, sizeof *tracker);
    state_of(tracker)->magic = TRACKER_MAGIC;
    return DECT_OK;
}

dect_status_t dect_tracker_add(dect_tracker_t *tracker, const dect_obs_t *obs, size_t count)
{
    state_t *st;
    dect_afield_t a;
    size_t i;

    if (tracker == NULL || (obs == NULL && count != 0u)) {
        return DECT_E_ARG;
    }
    st = state_of(tracker);
    if (st->magic != TRACKER_MAGIC) {
        return DECT_E_STATE;
    }
    for (i = 0u; i < count; i++) {
        if (obs[i].carrier >= DECT_CARRIERS || obs[i].direction > (uint8_t)DECT_DIR_PP) {
            return DECT_E_ARG;
        }
    }

    /* Identities first, so that a QT can be matched to an NT from the same capture. */
    for (i = 0u; i < count; i++) {
        bump(&st->stats.observations);
        if (is_duplicate(obs, count, i)) {
            bump(&st->stats.duplicates);
        } else if (dect_mac_parse(obs[i].afield, &a) != DECT_OK) {
            bump(&st->stats.crc_bad);
            if (obs[i].direction == (uint8_t)DECT_DIR_PP && passes_inverted(obs[i].afield)) {
                bump(&st->stats.inverted_spectrum);
            }
        } else {
            bump(&st->stats.crc_good);
            if (a.kind == DECT_TAIL_NT) {
                add_nt(st, &obs[i], a.tail);
            }
        }
    }
    for (i = 0u; i < count; i++) {
        if (obs[i].direction == (uint8_t)DECT_DIR_FP && !is_duplicate(obs, count, i) &&
            dect_mac_parse(obs[i].afield, &a) == DECT_OK && a.kind == DECT_TAIL_QT) {
            add_qt(st, &obs[i], a.tail);
        }
    }
    return DECT_OK;
}

dect_status_t dect_tracker_get(const dect_tracker_t *tracker, size_t index, dect_base_t *out)
{
    const state_t *st;

    if (tracker == NULL || out == NULL) {
        return DECT_E_ARG;
    }
    st = const_state_of(tracker);
    if (st->magic != TRACKER_MAGIC) {
        return DECT_E_STATE;
    }
    if (index >= st->base_count) {
        return DECT_E_RANGE;
    }
    *out = st->base[index].pub;
    return DECT_OK;
}

dect_status_t dect_tracker_count(const dect_tracker_t *tracker, size_t *count)
{
    const state_t *st;

    if (tracker == NULL || count == NULL) {
        return DECT_E_ARG;
    }
    st = const_state_of(tracker);
    if (st->magic != TRACKER_MAGIC) {
        return DECT_E_STATE;
    }
    *count = st->base_count;
    return DECT_OK;
}

dect_status_t dect_tracker_stats(const dect_tracker_t *tracker, dect_tracker_stats_t *out)
{
    const state_t *st;

    if (tracker == NULL || out == NULL) {
        return DECT_E_ARG;
    }
    st = const_state_of(tracker);
    if (st->magic != TRACKER_MAGIC) {
        return DECT_E_STATE;
    }
    *out = st->stats;
    return DECT_OK;
}
