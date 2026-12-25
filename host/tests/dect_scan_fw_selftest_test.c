/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * The firmware's `selftest` input through the real receive chain, laid out as the firmware lays it out: one
 * stride from selftest_fill(), five times over as one capture. Copies must be a packet length apart, as
 * on air. The input has to cost what a real capture costs, so it may hold hardly any exact zero sample: the
 * discriminator skips its division on those. The packet was made without the receiver
 * (firmware/dect_scan/gen_selftest_burst.py); the RFPI is the architecture's.
 */
#include <stdio.h>
#include <string.h>

#include "dect_mac.h"
#include "dect_mask.h"
#include "dect_phy.h"

#include "../../firmware/dect_scan/main/selftest_fill.h"

#define COPIES 5u
#define STRIDE 6144u /* as in app_main.c; a P32 packet is 424 symbols, 5889 samples */
#define BURSTS_MAX 64u

int main(void)
{
    static const uint8_t rfpi[DECT_RFPI_BYTES] = {0x00, 0x4E, 0xB4, 0xBD, 0x50};
    static const dect_phy_config_t config = {0x1F, DECT_PHY_SYNC_ERRORS_DEFAULT};
    static dect_phy_t phy;
    static dect_burst_t bursts[BURSTS_MAX];
    static dect_window_t windows[DECT_MASK_WINDOWS_MAX];
    static uint32_t input[STRIDE];
    static uint32_t out[COPIES * STRIDE];
    dect_capture_t capture;
    size_t count = 0;
    size_t nw = 0;
    size_t good = 0;
    uint32_t matches = 0;
    int failures = 0;

    uint32_t zeros = 0;

    selftest_fill(input, STRIDE);
    for (uint32_t n = 0; n < STRIDE; n++) {
        zeros += (dect_iq_i(input[n]) == 0 && dect_iq_q(input[n]) == 0);
    }
    printf("exact zero samples: %lu of %u\n", (unsigned long)zeros, (unsigned)STRIDE);
    if (zeros > STRIDE / 50u) {
        printf("FAIL: more than 2 %% of the input is exact zeros\n");
        failures++;
    }
    memset(&capture, 0, sizeof(capture));
    for (uint32_t s = 0; s < COPIES; s++) {
        capture.seg[s].words = input;
        capture.seg[s].count = STRIDE;
    }
    capture.segs = COPIES;
    if (dect_phy_init(&phy, &config) != DECT_OK ||
        dect_phy_process(&phy, &capture, bursts, BURSTS_MAX, &count) != DECT_OK) {
        printf("FAIL: the phy did not run\n");
        return 1;
    }
    for (size_t i = 0; i < count; i++) {
        dect_afield_t a;

        if (dect_mac_parse(bursts[i].afield, &a) != DECT_OK) {
            continue;
        }
        printf("carrier %u dir %u start %ld offset %ld power %lu sync errors %u\n", (unsigned)bursts[i].carrier,
               (unsigned)bursts[i].direction, (long)bursts[i].start_sample, (long)bursts[i].freq_offset_hz,
               (unsigned long)bursts[i].power, (unsigned)bursts[i].sync_errors);
        bursts[good++] = bursts[i];
        if (bursts[i].carrier == DECT_SELFTEST_CARRIER && bursts[i].direction == (uint8_t)DECT_DIR_FP &&
            a.header == 0x6E && a.kind == (uint8_t)DECT_TAIL_NT && memcmp(a.tail, rfpi, DECT_RFPI_BYTES) == 0) {
            matches++;
        }
    }
    if (matches != COPIES) {
        printf("FAIL: %lu of %u copies decoded\n", (unsigned long)matches, (unsigned)COPIES);
        failures++;
    }
    /* and what an export of it would hold: one window per decoded packet, nothing of the rest */
    if (dect_mask_windows(&capture, bursts, good, windows, DECT_MASK_WINDOWS_MAX, &nw) != DECT_OK ||
        dect_mask_read(&capture, windows, nw, 0, COPIES * STRIDE, out) != DECT_OK) {
        printf("FAIL: mask\n");
        return 1;
    }
    for (size_t w = 0; w < nw; w++) {
        printf("window %lu + %lu\n", (unsigned long)windows[w].start, (unsigned long)windows[w].len);
        if (windows[w].len > 1601u) {
            printf("FAIL: a window longer than a decoded packet's\n");
            failures++;
        }
    }
    printf("dect_scan_fw_selftest_test: %d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
