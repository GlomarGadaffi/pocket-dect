/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Privacy mask for raw capture export: only the start of each packet (preamble, sync, A field) may
 * leave the board; every other sample is exported as zero. Frozen interface.
 * Portable C11, no heap. Implemented in components/dect_sched. The mask is the only permitted source
 * of exported I/Q.
 *
 * The mask works in time on the wideband capture. It cannot separate packets that overlap in time on
 * different carriers.
 */
#ifndef DECT_MASK_H
#define DECT_MASK_H

#include "dect_phy.h"

#define DECT_MASK_BLOCK_SAMPLES 160u /* 10 us: power is measured per block */
/* A decoded packet keeps samples [start_sample - LEAD, start_sample + TAIL): 96 symbols are
 * 1333 samples; TAIL adds two symbols. */
#define DECT_MASK_SYNC_LEAD_SAMPLES 240u
#define DECT_MASK_SYNC_TAIL_SAMPLES 1361u
/* An undecoded energy onset keeps this many samples from the start of the block where it rose above
 * the floor. Preamble, S and A fields are 1333 samples and a kept onset lies less than 53 samples
 * after the packet's first sample, so no B-field symbol is kept (a few last A-field bits are lost). */
#define DECT_MASK_ENERGY_KEEP_SAMPLES 1280u
/* No second energy onset this soon after one (400 us: longer than a P32 packet). */
#define DECT_MASK_HOLDOFF_SAMPLES 6400u
/* A block is loud when its mean power exceeds this multiple of the quietest block's, and above the
 * floor when it exceeds the smaller multiple. Here power is taken about the mean of I and Q over the
 * whole capture, so that LO leakage does not count. */
#define DECT_MASK_THRESHOLD_RATIO 4u
#define DECT_MASK_FLOOR_RATIO 2u

#define DECT_MASK_WINDOWS_MAX 64u

typedef struct {
    uint32_t start; /* capture sample */
    uint32_t len;
} dect_window_t;

/* Mean I^2+Q^2 of block `block` (samples block*160 ...); a short last block is averaged over what it
 * has. As received, DC included. Carries no modulation content: safe to export. DECT_E_RANGE past the
 * last block. */
dect_status_t dect_mask_block_power(const dect_capture_t *capture, uint32_t block, uint32_t *power);

#define DECT_ENVELOPE_RUNS_MAX 16u

typedef struct {
    uint32_t first_block;
    uint32_t blocks;
    uint32_t peak; /* the loudest block of the run */
} dect_run_t;

typedef struct {
    uint32_t quietest; /* over all blocks of the capture */
    uint32_t loudest;
    uint32_t runs; /* all that were found; run[] holds the first DECT_ENVELOPE_RUNS_MAX */
    dect_run_t run[DECT_ENVELOPE_RUNS_MAX];
} dect_envelope_t;

/*
 * Where the energy is in a capture: the runs of blocks whose power exceeds DECT_MASK_THRESHOLD_RATIO times
 * the quietest block's. All powers here are taken about the mean of I and Q over the whole capture, so that
 * LO leakage does not hide a packet. Carries no modulation content.
 * This is a power detector over the whole 16 MHz, so it needs more signal than the demodulator does: no run
 * does not mean that no packet can be decoded.
 * DECT_E_FULL: more runs than run[] holds. DECT_E_ARG: NULL or a malformed capture; nothing is written.
 */
dect_status_t dect_mask_envelope(const dect_capture_t *capture, dect_envelope_t *envelope);

/*
 * Build the keep-windows, sorted and non-overlapping.
 * For each burst: the sync window above, clipped to the capture.
 * For each energy onset that no sync window touches: DECT_MASK_ENERGY_KEEP_SAMPLES. An onset is the
 * first block of a run of blocks above the floor, and counts only if the run has a loud block. A run
 * that includes the first block never counts, because its packet may have started earlier. So a weak
 * packet that turns loud inside its B field opens nothing there.
 * An energy onset that a sync window touches adds nothing.
 * bursts may be NULL if burst_count is 0. DECT_E_FULL: more windows than capacity; the first
 * `capacity` are valid (the rest stays masked). DECT_E_ARG: NULL, capacity 0, malformed capture.
 */
dect_status_t dect_mask_windows(const dect_capture_t *capture, const dect_burst_t *bursts,
                                size_t burst_count, dect_window_t *windows, size_t capacity,
                                size_t *count);

/* Copy samples first .. first+count-1 into out, writing 0 for every sample outside the windows.
 * DECT_E_ARG: NULL (windows may be NULL if window_count is 0) or a range past the capture. */
dect_status_t dect_mask_read(const dect_capture_t *capture, const dect_window_t *windows,
                             size_t window_count, uint32_t first, uint32_t count, uint32_t *out);

#endif /* DECT_MASK_H */
