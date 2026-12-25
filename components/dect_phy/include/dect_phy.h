/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Receive PHY: channelise a wideband capture, demodulate GFSK, find the S field, slice the A field.
 * Frozen interface. Portable C11, integer arithmetic only, no heap, no recursion, no globals.
 *
 * Privacy rule: no symbol after a63 (symbol 95 counted from p0) is written to any output or stored.
 * The sync search runs over every symbol but holds only its 32-symbol window.
 */
#ifndef DECT_PHY_H
#define DECT_PHY_H

#include "dect_common.h"

#define DECT_PHY_AFIELD_BYTES 8u
#define DECT_PHY_SYNC_ERRORS_LIMIT 4u
#define DECT_PHY_SYNC_ERRORS_DEFAULT 2u

/* Working storage. The implementation checks its own layout with _Static_assert against this. */
#define DECT_PHY_STATE_BYTES 24576u

typedef struct {
    uint64_t opaque[DECT_PHY_STATE_BYTES / 8u];
} dect_phy_t;

typedef struct {
    uint8_t carrier_mask;    /* bit n enables carrier index n; 1..0x1F */
    uint8_t max_sync_errors; /* bit errors accepted over the 32-bit S field, 0..4 */
} dect_phy_config_t;

typedef struct {
    /* Capture sample at which symbol p0 starts, filter delay removed. May be negative. */
    int32_t start_sample;
    /* Received carrier minus (DECT_LO_HZ + dect_carrier_offset_hz(carrier)), Hz. */
    int32_t freq_offset_hz;
    /* Mean I^2+Q^2 over the S and A fields after channel filtering, in input LSB^2, scaled so that a
     * steady carrier of amplitude a at the channel centre reads a*a. */
    uint32_t power;
    uint8_t carrier;     /* index 0..4 */
    uint8_t direction;   /* dect_dir_t, from which S field matched */
    uint8_t sync_errors; /* mismatches over the 32-bit S field */
    /* a0..a63 as sliced: a0 is bit 7 of afield[0]. Not CRC checked; see dect_mac. A handset packet is
     * reported as received, never inverted. */
    uint8_t afield[DECT_PHY_AFIELD_BYTES];
} dect_burst_t;

/* Set up *phy. DECT_E_ARG for a NULL pointer or a config value out of range. */
dect_status_t dect_phy_init(dect_phy_t *phy, const dect_phy_config_t *config);

/*
 * Process one capture. Captures are independent: no signal state carries over between calls.
 * The mean of I and of Q over the capture (LO leakage) is subtracted from every sample first.
 *
 * A packet is reported when its S field matches (base or handset pattern) within max_sync_errors and
 * all of a0..a63 lie inside the capture. Each packet appears at most once per carrier. Also dropped:
 *  - a second match on the same carrier within 420 symbols of one, unless it is 3 dB stronger (a packet's
 *    own B field can imitate an S field);
 *  - a match more than 400 kHz off the carrier;
 *  - images and clipping products, if the source carrier is enabled: a report at least 20 dB weaker
 *    than one on another carrier at the same time with the same or the inverted A field, or weaker by
 *    any amount with the inverted A field and the other direction. After DECT_E_FULL this is done over
 *    what fitted.
 * Results are grouped by carrier index and ascending in start_sample within a carrier.
 *
 * *count is the number written (<= capacity). DECT_E_FULL if more were found than fit.
 * DECT_E_ARG: NULL pointer, capacity 0, or a malformed capture (dect_common.h). DECT_E_STATE: *phy
 * not initialised.
 */
dect_status_t dect_phy_process(dect_phy_t *phy, const dect_capture_t *capture, dect_burst_t *bursts,
                               size_t capacity, size_t *count);

#endif /* DECT_PHY_H */
