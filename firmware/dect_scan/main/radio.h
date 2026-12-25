/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Receive-only use of the esp_sdr driver at the DECT US centre frequency. All calls from one task on one core.
 * Return values are 0 or a negative errno value as esp_sdr returns them.
 */
#ifndef RADIO_H
#define RADIO_H

#include <stdbool.h>
#include <stdint.h>

#include "dect_common.h"

#define RADIO_LPF_DEFAULT 48
#define RADIO_GAIN_DEFAULT 40
/* Plan a capture at least this far ahead: 2 ms. */
#define RADIO_LEAD_CYCLES 480000u

/* Bring the radio up and set crystal correction, frequency, filter and gain. *vco_warning is set if the PLL ended
 * outside its window (it may still lock). On failure *step names the call that failed. */
int radio_start(int32_t ppb, int lpf, int gain, bool *vco_warning, const char **step);
/* Each needs a started radio. */
int radio_set_ppb(int32_t ppb);
int radio_set_gain(int index);
int radio_set_lpf(int code);
/*
 * One gapless capture of DECT_SPAN_SAMPLES at cycle `at_cycles` (at once if that has passed). The words stay in the
 * radio's banks until the next capture. *t0_cycles is the cycle count at the first sample.
 */
int radio_capture(uint64_t at_cycles, dect_capture_t *capture, uint64_t *t0_cycles);

#endif /* RADIO_H */
