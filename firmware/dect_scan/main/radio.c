/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <errno.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <esp_sdr/esp_sdr.h>

#include "sdr_os.h"

#include "capture_clip.h"
#include "radio.h"

/* kHz added to the whole-MHz tune. Not in esp_sdr's public headers; upstream's apps declare it the same way
 * (third_party/NoModem/apps/cell_scan/main/scan.c:24). */
extern int32_t esp_sdr_fofs_khz;

#define CYCLES_PER_MS 240000u
#define WAIT_MAX_US 4000u /* longest wait inside the driver, interrupts masked */
#define SLEEP_MARGIN_MS 2u

#define SPAN_SEGS (sizeof(((struct esp_sdr_rx_span *)0)->seg) / sizeof(((struct esp_sdr_rx_span *)0)->seg[0]))
_Static_assert(SPAN_SEGS <= DECT_CAPTURE_SEGS_MAX, "a span has more runs than dect_capture_t");
_Static_assert(ESP_SDR_RX_SPAN_MAX == DECT_SPAN_SAMPLES, "the span length changed upstream");

/* -ERANGE means tuned, with the VCO outside its window: carry on and tell the caller. */
static int tuned(int rc, bool *vco_warning)
{
    if (rc == -ERANGE) {
        *vco_warning = true;
        return 0;
    }
    return rc;
}

int radio_start(int32_t ppb, int lpf, int gain, bool *vco_warning, const char **step)
{
    int rc;

    *vco_warning = false;
    *step = "crystal correction";
    rc = tuned(esp_sdr_set_freq_corr_ppb(ppb), vco_warning);
    if (rc != 0) {
        return rc;
    }
    esp_sdr_fofs_khz = DECT_LO_EXTRA_KHZ;
    *step = "init";
    rc = esp_sdr_init();
    if (rc != 0) {
        return rc;
    }
    *step = "frequency";
    rc = tuned(esp_sdr_set_freq(DECT_LO_WHOLE_MHZ), vco_warning);
    if (rc != 0) {
        return rc;
    }
    *step = "low-pass filter";
    rc = esp_sdr_rx_set_lpf(lpf);
    if (rc != 0) {
        return rc;
    }
    *step = "gain";
    return esp_sdr_rx_set_gain(gain);
}

int radio_set_ppb(int32_t ppb)
{
    bool vco_warning = false;

    return tuned(esp_sdr_set_freq_corr_ppb(ppb), &vco_warning);
}

int radio_set_gain(int index)
{
    return esp_sdr_rx_set_gain(index);
}

int radio_set_lpf(int code)
{
    return esp_sdr_rx_set_lpf(code);
}

int radio_capture(uint64_t at_cycles, dect_capture_t *capture, uint64_t *t0_cycles)
{
    struct esp_sdr_rx_span span;
    const uint64_t now = sdr_cycles64();
    int rc;

    if (at_cycles > now) {
        const uint64_t ms = (at_cycles - now) / CYCLES_PER_MS;

        /* vTaskDelay() may end up to a tick early, never more than that late at this priority */
        if (ms > SLEEP_MARGIN_MS) {
            vTaskDelay(pdMS_TO_TICKS(ms - SLEEP_MARGIN_MS));
        }
    }
    rc = esp_sdr_rx_capture_span_at(ESP_SDR_RATE_16MSPS, DECT_SPAN_SAMPLES, at_cycles, WAIT_MAX_US, NULL, NULL,
                                    &span);
    if (rc != 0) {
        return rc;
    }
    if (span.segs < 1u || span.segs > DECT_CAPTURE_SEGS_MAX) {
        return -EIO;
    }
    memset(capture, 0, sizeof(*capture));
    for (uint32_t s = 0; s < span.segs; s++) {
        capture->seg[s].words = span.seg[s].words;
        capture->seg[s].count = span.seg[s].count;
    }
    capture->segs = span.segs;
    /* the span is usually a few samples longer than asked: see capture_clip.h */
    if (capture_clip(capture, DECT_SPAN_SAMPLES) != DECT_OK) {
        return -EIO;
    }
    *t0_cycles = span.t0;
    return 0;
}
