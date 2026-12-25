/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Privacy mask (dect_mask.h). The energy windows and dect_mask_envelope() compare block powers about the
 * capture's mean, so that LO leakage does not hide a packet; dect_mask_block_power() reports the power as
 * received.
 * Where the header leaves room, this errs towards masking more:
 * - a capture that starts loud holds energy onsets off as if it had begun with one, because that packet's B field
 *   is still on the air;
 * - a decoded packet holds energy onsets off for the same time after its start, so a level dip in its B field
 *   cannot open a window there.
 * An undecoded packet keeps DECT_MASK_ENERGY_KEEP_SAMPLES from where its energy rose, which ends before its
 * B field (dect_mask.h). Packets that overlap in time on different carriers cannot be separated.
 */
#include <stdbool.h>
#include <string.h>

#include "dect_mask.h"

#define WORD_USED_BITS 0x000FFFFFu /* bits 31:20 of a raw word are undefined */

/* Validate a capture and return its total length. */
static dect_status_t capture_total(const dect_capture_t *capture, uint32_t *total)
{
    uint64_t sum = 0;

    if (capture == NULL || capture->segs < 1u || capture->segs > DECT_CAPTURE_SEGS_MAX) {
        return DECT_E_ARG;
    }
    for (uint32_t s = 0; s < capture->segs; s++) {
        if (capture->seg[s].words == NULL || capture->seg[s].count < 1u ||
            capture->seg[s].count > DECT_CAPTURE_SAMPLES_MAX) {
            return DECT_E_ARG;
        }
        sum += capture->seg[s].count;
    }
    if (sum > DECT_CAPTURE_SAMPLES_MAX) {
        return DECT_E_ARG;
    }
    *total = (uint32_t)sum;
    return DECT_OK;
}

/* Sample n of a validated capture; n is below its total. */
static uint32_t word_at(const dect_capture_t *capture, uint32_t n)
{
    for (uint32_t s = 0; s < capture->segs; s++) {
        if (n < capture->seg[s].count) {
            return capture->seg[s].words[n];
        }
        n -= capture->seg[s].count;
    }
    return 0u;
}

static uint32_t block_count(uint32_t total)
{
    return (total + DECT_MASK_BLOCK_SAMPLES - 1u) / DECT_MASK_BLOCK_SAMPLES;
}

typedef struct {
    int32_t i;
    int32_t q;
} offset_t;

/* Mean I and Q of the capture, rounded to nearest. */
static offset_t capture_dc(const dect_capture_t *capture, uint32_t total)
{
    int64_t sum_i = 0;
    int64_t sum_q = 0;
    const int64_t half = (int64_t)(total / 2u);
    offset_t dc;

    for (uint32_t s = 0; s < capture->segs; s++) {
        for (uint32_t n = 0; n < capture->seg[s].count; n++) {
            sum_i += dect_iq_i(capture->seg[s].words[n]);
            sum_q += dect_iq_q(capture->seg[s].words[n]);
        }
    }
    dc.i = (int32_t)((sum_i + (sum_i >= 0 ? half : -half)) / (int64_t)total);
    dc.q = (int32_t)((sum_q + (sum_q >= 0 ? half : -half)) / (int64_t)total);
    return dc;
}

/* Mean (I - dc.i)^2 + (Q - dc.q)^2 of a block that starts inside the capture. Each difference is at most
 * 1023, so the sum is at most 160 * 2 * 1023^2. */
static uint32_t block_mean(const dect_capture_t *capture, uint32_t total, uint32_t block, offset_t dc)
{
    const uint32_t start = block * DECT_MASK_BLOCK_SAMPLES;
    const uint32_t left = total - start;
    const uint32_t len = left < DECT_MASK_BLOCK_SAMPLES ? left : DECT_MASK_BLOCK_SAMPLES;
    uint32_t sum = 0;

    for (uint32_t n = 0; n < len; n++) {
        const uint32_t word = word_at(capture, start + n);
        const int32_t i = dect_iq_i(word) - dc.i;
        const int32_t q = dect_iq_q(word) - dc.q;

        sum += (uint32_t)(i * i + q * q);
    }
    return sum / len;
}

dect_status_t dect_mask_block_power(const dect_capture_t *capture, uint32_t block, uint32_t *power)
{
    uint32_t total = 0;
    const dect_status_t rc = capture_total(capture, &total);

    if (rc != DECT_OK || power == NULL) {
        return DECT_E_ARG;
    }
    if (block >= block_count(total)) {
        return DECT_E_RANGE;
    }
    *power = block_mean(capture, total, block, (offset_t){0, 0});
    return DECT_OK;
}

dect_status_t dect_mask_envelope(const dect_capture_t *capture, dect_envelope_t *envelope)
{
    uint32_t total = 0;
    uint32_t blocks;
    uint32_t quietest = UINT32_MAX;
    uint32_t loudest = 0;
    uint32_t first = 0;
    uint32_t peak = 0; /* not 0 inside a run */
    offset_t dc;

    if (capture_total(capture, &total) != DECT_OK || envelope == NULL) {
        return DECT_E_ARG;
    }
    blocks = block_count(total);
    dc = capture_dc(capture, total);
    for (uint32_t b = 0; b < blocks; b++) {
        const uint32_t mean = block_mean(capture, total, b, dc);

        quietest = mean < quietest ? mean : quietest;
        loudest = mean > loudest ? mean : loudest;
    }
    memset(envelope, 0, sizeof(*envelope));
    envelope->quietest = quietest;
    envelope->loudest = loudest;
    /* one block past the end closes a run that reaches it */
    for (uint32_t b = 0; b <= blocks; b++) {
        const uint32_t mean = b < blocks ? block_mean(capture, total, b, dc) : 0u;

        /* a block's mean is at most 2 * 1023^2, so this cannot overflow */
        if (b < blocks && mean > quietest * DECT_MASK_THRESHOLD_RATIO) {
            first = peak == 0u ? b : first;
            peak = mean > peak ? mean : peak;
        } else if (peak != 0u) {
            if (envelope->runs < DECT_ENVELOPE_RUNS_MAX) {
                envelope->run[envelope->runs] = (dect_run_t){first, b - first, peak};
            }
            envelope->runs++;
            peak = 0;
        }
    }
    return envelope->runs > DECT_ENVELOPE_RUNS_MAX ? DECT_E_FULL : DECT_OK;
}

typedef struct {
    dect_window_t *w;
    size_t capacity;
    size_t count;
    bool full;
} window_list_t;

/* Add [start, end) keeping the list sorted and non-overlapping; when full, the earliest windows win. */
static void window_add(window_list_t *list, uint32_t start, uint32_t end)
{
    size_t i = 0;
    size_t j;

    while (i < list->count && list->w[i].start + list->w[i].len < start) {
        i++;
    }
    for (j = i; j < list->count && list->w[j].start <= end; j++) {
        const uint32_t other_end = list->w[j].start + list->w[j].len;

        start = list->w[j].start < start ? list->w[j].start : start;
        end = other_end > end ? other_end : end;
    }
    if (j == i) { /* nothing to merge with: open a gap at i */
        if (list->count == list->capacity) {
            list->full = true;
            if (i == list->capacity) {
                return;
            }
            list->count--; /* the latest window goes */
        }
        memmove(&list->w[i + 1u], &list->w[i], (list->count - i) * sizeof(list->w[0]));
        list->count++;
    } else if (j > i + 1u) { /* several merged into one */
        memmove(&list->w[i + 1u], &list->w[j], (list->count - j) * sizeof(list->w[0]));
        list->count -= j - i - 1u;
    }
    list->w[i].start = start;
    list->w[i].len = end - start;
}

/* True if a decoded packet explains or forbids an energy window starting at sample `s`. */
static bool burst_covers(const dect_burst_t *bursts, size_t burst_count, uint32_t s)
{
    for (size_t b = 0; b < burst_count; b++) {
        const int64_t p0 = bursts[b].start_sample;
        const int64_t first = p0 - (int64_t)DECT_MASK_SYNC_LEAD_SAMPLES;
        const int64_t end = p0 + (int64_t)DECT_MASK_SYNC_TAIL_SAMPLES;
        const bool touches = first <= (int64_t)s + DECT_MASK_ENERGY_KEEP_SAMPLES && end >= (int64_t)s;
        const bool held_off = (int64_t)s >= first && (int64_t)s < p0 + (int64_t)DECT_MASK_HOLDOFF_SAMPLES;

        if (touches || held_off) {
            return true;
        }
    }
    return false;
}

static void add_energy_windows(const dect_capture_t *capture, uint32_t total, const dect_burst_t *bursts,
                               size_t burst_count, window_list_t *list)
{
    const uint32_t blocks = block_count(total);
    const offset_t dc = capture_dc(capture, total);
    uint32_t quietest = UINT32_MAX;
    uint32_t threshold;
    uint32_t floor_power;
    uint32_t onset = 0;
    uint32_t rise = 0; /* first block of the current run above the floor */
    bool in_run;
    bool counted; /* this run has had its onset */
    bool have_onset;

    for (uint32_t b = 0; b < blocks; b++) {
        const uint32_t mean = block_mean(capture, total, b, dc);

        quietest = mean < quietest ? mean : quietest;
    }
    /* a block's mean is at most 2 * 1023^2, so these cannot overflow */
    threshold = quietest * DECT_MASK_THRESHOLD_RATIO;
    floor_power = quietest * DECT_MASK_FLOOR_RATIO;

    /* a run that reaches back to the first block has no onset: see the top of the file */
    in_run = block_mean(capture, total, 0u, dc) > floor_power;
    counted = in_run;
    have_onset = block_mean(capture, total, 0u, dc) > threshold;
    for (uint32_t b = 1; b < blocks; b++) {
        const uint32_t mean = block_mean(capture, total, b, dc);
        uint32_t s;

        if (mean <= floor_power) {
            in_run = false;
            continue;
        }
        if (!in_run) {
            in_run = true;
            counted = false;
            rise = b;
        }
        if (counted || mean <= threshold) {
            continue;
        }
        counted = true;
        s = rise * DECT_MASK_BLOCK_SAMPLES;
        if (have_onset && s - onset < DECT_MASK_HOLDOFF_SAMPLES) {
            continue;
        }
        if (!burst_covers(bursts, burst_count, s)) {
            const uint32_t left = total - s;
            const uint32_t keep = left < DECT_MASK_ENERGY_KEEP_SAMPLES ? left : DECT_MASK_ENERGY_KEEP_SAMPLES;

            window_add(list, s, s + keep);
        }
        onset = s;
        have_onset = true;
    }
}

dect_status_t dect_mask_windows(const dect_capture_t *capture, const dect_burst_t *bursts,
                                size_t burst_count, dect_window_t *windows, size_t capacity,
                                size_t *count)
{
    uint32_t total = 0;
    window_list_t list;

    if (capture_total(capture, &total) != DECT_OK || (bursts == NULL && burst_count != 0u) ||
        windows == NULL || capacity == 0u || count == NULL) {
        return DECT_E_ARG;
    }
    list.w = windows;
    list.capacity = capacity;
    list.count = 0;
    list.full = false;

    for (size_t b = 0; b < burst_count; b++) {
        int64_t start = (int64_t)bursts[b].start_sample - (int64_t)DECT_MASK_SYNC_LEAD_SAMPLES;
        int64_t end = (int64_t)bursts[b].start_sample + (int64_t)DECT_MASK_SYNC_TAIL_SAMPLES;

        start = start < 0 ? 0 : start;
        end = end > (int64_t)total ? (int64_t)total : end;
        if (start < end) {
            window_add(&list, (uint32_t)start, (uint32_t)end);
        }
    }
    add_energy_windows(capture, total, bursts, burst_count, &list);
    *count = list.count;
    return list.full ? DECT_E_FULL : DECT_OK;
}

dect_status_t dect_mask_read(const dect_capture_t *capture, const dect_window_t *windows,
                             size_t window_count, uint32_t first, uint32_t count, uint32_t *out)
{
    uint32_t total = 0;

    if (capture_total(capture, &total) != DECT_OK || out == NULL || (windows == NULL && window_count != 0u) ||
        first > total || count > total - first) {
        return DECT_E_ARG;
    }
    for (uint32_t n = 0; n < count; n++) {
        out[n] = 0u;
    }
    for (size_t w = 0; w < window_count; w++) {
        const uint64_t window_end = (uint64_t)windows[w].start + windows[w].len;
        const uint32_t lo = windows[w].start > first ? windows[w].start : first;
        const uint32_t hi = window_end < (uint64_t)first + count ? (uint32_t)window_end : first + count;

        for (uint32_t n = lo; n < hi; n++) {
            out[n - first] = word_at(capture, n) & WORD_USED_BITS;
        }
    }
    return DECT_OK;
}
