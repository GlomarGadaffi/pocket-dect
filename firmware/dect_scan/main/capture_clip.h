/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Cut a capture down to its first `limit` samples. Portable C11, host tested.
 *
 * A span capture ends a fixed count after the last bank switch, so it is longer than asked by however late that
 * switch was, plus what the engine wrote before the driver first read its position
 * (third_party/NoModem/components/common/esp_sdr/src/esp_sdr_rx_span.c, the end of span_locked). The processing and
 * the export want exactly DECT_SPAN_SAMPLES.
 */
#ifndef CAPTURE_CLIP_H
#define CAPTURE_CLIP_H

#include "dect_common.h"

/* DECT_E_ARG: NULL, limit 0 or a segment count out of range. DECT_E_RANGE: the capture is shorter than `limit`
 * (then nothing is changed). */
static inline dect_status_t capture_clip(dect_capture_t *capture, uint32_t limit)
{
    uint32_t left = limit;

    if (capture == NULL || limit == 0u || capture->segs < 1u || capture->segs > DECT_CAPTURE_SEGS_MAX) {
        return DECT_E_ARG;
    }
    for (uint32_t s = 0; s < capture->segs; s++) {
        if (capture->seg[s].count >= left) {
            capture->seg[s].count = left;
            capture->segs = s + 1u;
            return DECT_OK;
        }
        left -= capture->seg[s].count;
    }
    return DECT_E_RANGE;
}

#endif /* CAPTURE_CLIP_H */
