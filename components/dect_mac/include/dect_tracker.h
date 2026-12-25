/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Slot and frame tracker and the bounded table of bases seen. Frozen interface.
 * Portable C11, no heap. Implemented in components/dect_mac. Takes its own observation type, so it
 * does not depend on dect_phy.
 */
#ifndef DECT_TRACKER_H
#define DECT_TRACKER_H

#include "dect_mac.h"

#define DECT_TRACKER_BASES_MAX 8u
/* Two sightings are the same slot position if their times agree modulo a frame within this (20 us). */
#define DECT_TRACKER_PHASE_TOL_TICKS 320u
/* A Qt and the identity it is matched with are at most this far apart in time (2 s): slot positions
 * drift, so an older pairing would say nothing about which base sent the Qt. */
#define DECT_TRACKER_QT_HOLD_TICKS (200ull * DECT_FRAME_TICKS)
/* Within one batch, equal A fields this close in time are one packet seen on two carriers. */
#define DECT_TRACKER_DUP_TICKS 200u
#define DECT_TRACKER_CONFIRM_COUNT 2u

#define DECT_TRACKER_STATE_BYTES 4096u

typedef struct {
    uint64_t opaque[DECT_TRACKER_STATE_BYTES / 8u];
} dect_tracker_t;

/* One received packet. */
typedef struct {
    uint64_t time_ticks; /* start of p0 on one clock shared by all captures, in DECT frame ticks:
                          * a base repeats every DECT_FRAME_TICKS (see dect_sched_time) */
    int32_t freq_offset_hz;
    uint32_t power;
    uint8_t carrier;
    uint8_t direction; /* dect_dir_t */
    uint8_t afield[DECT_AFIELD_BYTES];
} dect_obs_t;

typedef struct {
    uint8_t rfpi[DECT_RFPI_BYTES];
    uint8_t confirmed;    /* nt_from_base + nt_from_handset >= DECT_TRACKER_CONFIRM_COUNT */
    uint8_t carrier_mask; /* carrier indices on which a base NT was heard */
    uint8_t has_static;   /* static_info is valid (latest QH 0/1) */
    uint8_t has_ext;      /* ext_info is valid (latest QH 2) */
    uint8_t has_multiframe;
    uint8_t has_anchor;   /* frame_anchor_ticks is valid */
    uint32_t nt_from_base;
    uint32_t nt_from_handset;
    uint32_t qt_count;
    /* Start of slot 0 modulo DECT_FRAME_TICKS, from a QT static message: packet time minus the
     * packet's offset into the frame. That offset is slot_number slots, plus 12 slots if nr is 1
     * (EN 300 175-3 table 7.4), plus half a slot if start_position says f240 (table 7.6). Reserved
     * slot numbers (12..15) and start positions (1, 3) set no anchor. */
    uint32_t frame_anchor_ticks;
    uint32_t multiframe;
    uint64_t last_seen_ticks;
    int32_t freq_offset_hz; /* latest packet from the base, else latest from a handset */
    uint32_t power;         /* likewise */
    dect_qt_t static_info;
    dect_qt_t ext_info;
} dect_base_t;

typedef struct {
    uint32_t observations;
    uint32_t crc_good;
    uint32_t crc_bad;
    /* A handset-S-field packet whose R-CRC fails as received but passes with all 64 bits inverted.
     * A count above zero means the I/Q spectrum is inverted. */
    uint32_t inverted_spectrum;
    uint32_t duplicates;
    uint32_t qt_unmatched; /* QT packets that matched no base when last looked at */
    uint32_t evicted;
    uint32_t table_full;   /* new RFPI dropped because every entry is confirmed */
} dect_tracker_stats_t;

/* Empty the table and counters. DECT_E_ARG: NULL. */
dect_status_t dect_tracker_init(dect_tracker_t *tracker);

/*
 * Add the packets of one capture (count may be 0; obs may then be NULL). The batch is the unit for
 * duplicate removal: the copy with the highest power is kept. obs is not retained.
 *
 * NT creates or updates the base with that RFPI (dect_mac_is_identity). A QT carries no identity: it is
 * applied to the base whose latest base NT is on the same carrier, shares its slot position
 * (DECT_TRACKER_PHASE_TOL_TICKS) and is no further from it in time than DECT_TRACKER_QT_HOLD_TICKS. An
 * unmatched QT is held in a small bounded list, oldest dropped, and applied when such an NT arrives. Only packets with direction DECT_DIR_FP move slot
 * positions or carry QT. A full table evicts the longest-unseen unconfirmed entry; if there is none,
 * the new RFPI is dropped and counted. Confirmed entries do not age out.
 *
 * DECT_E_ARG: NULL, or a carrier or direction out of range (then nothing is added).
 * DECT_E_STATE: not initialised.
 */
dect_status_t dect_tracker_add(dect_tracker_t *tracker, const dect_obs_t *obs, size_t count);

/* Copy entry `index` (0 .. *count-1, stable until the next add or init). DECT_E_RANGE past the end. */
dect_status_t dect_tracker_get(const dect_tracker_t *tracker, size_t index, dect_base_t *out);

dect_status_t dect_tracker_count(const dect_tracker_t *tracker, size_t *count);

dect_status_t dect_tracker_stats(const dect_tracker_t *tracker, dect_tracker_stats_t *out);

#endif /* DECT_TRACKER_H */
