/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Status codes, capture geometry and the raw sample format shared by every module. Frozen interface.
 *
 * Deliberately no protocol bits here (sync words, CRC polynomial, field layouts): dect_synth and the
 * receive chain each take those from the specification, so that one cannot hide the other's mistake.
 *
 * Time unit: one "tick" is one sample at 16 MS/s (62.5 ns, 15 CPU cycles at 240 MHz).
 */
#ifndef DECT_COMMON_H
#define DECT_COMMON_H

#include <stddef.h>
#include <stdint.h>

/* Every fallible dect_* function returns one of these and writes results through out-parameters.
 * On DECT_E_ARG nothing is written. */
typedef enum {
    DECT_OK = 0,
    DECT_E_ARG = -1,   /* NULL pointer, value out of range, malformed capture */
    DECT_E_FULL = -2,  /* output capacity reached; the output holds the first `capacity` results */
    DECT_E_CRC = -3,   /* R-CRC mismatch */
    DECT_E_STATE = -4, /* object not initialised */
    DECT_E_RANGE = -5  /* index past the end */
} dect_status_t;

/* Direction of a packet, told by its S field. */
typedef enum {
    DECT_DIR_FP = 0, /* sent by a fixed part (base) */
    DECT_DIR_PP = 1  /* sent by a portable part (handset) */
} dect_dir_t;

#define DECT_SAMPLE_RATE_HZ 16000000u
#define DECT_SYMBOL_RATE_HZ 1152000u

/* Receiver centre frequency: half a carrier spacing below carrier index 2, so no carrier sits at DC. */
#define DECT_LO_HZ 1924128000u
#define DECT_LO_WHOLE_MHZ 1924u /* for esp_sdr_set_freq() */
#define DECT_LO_EXTRA_KHZ 128   /* for esp_sdr_fofs_khz */

/* US carriers by index 0..4. The broadcast carrier number is index + DECT_CARRIER_NUMBER_BASE. */
#define DECT_CARRIERS 5u
#define DECT_CARRIER_NUMBER_BASE 23u
#define DECT_CARRIER0_HZ 1921536000u
#define DECT_CARRIER_SPACING_HZ 1728000u

/* Offset of carrier `index` (0..4) from DECT_LO_HZ: -2592, -864, +864, +2592, +4320 kHz. */
static inline int32_t dect_carrier_offset_hz(uint32_t index)
{
    return (int32_t)(DECT_CARRIER0_HZ + index * DECT_CARRIER_SPACING_HZ) - (int32_t)DECT_LO_HZ;
}

/* A 10 ms frame of 24 slots. A slot is 6666 2/3 ticks. */
#define DECT_FRAME_TICKS 160000u
#define DECT_SLOTS 24u

/* Samples in one firmware span capture (ESP_SDR_RX_SPAN_MAX), 2.88 ms. */
#define DECT_SPAN_SAMPLES 46080u

/*
 * Raw sample word, as the esp_sdr receive path writes it: Q in bits 9:0, I in bits 19:10, both
 * two's complement -512..511. Bits 31:20 are undefined: ignore them.
 * A ".iq" file is a headerless stream of these words, little-endian, at DECT_SAMPLE_RATE_HZ,
 * centred on DECT_LO_HZ.
 */
static inline int16_t dect_iq_i(uint32_t word)
{
    return (int16_t)((int32_t)(((word >> 10) & 0x3FFu) ^ 0x200u) - 0x200);
}

static inline int16_t dect_iq_q(uint32_t word)
{
    return (int16_t)((int32_t)((word & 0x3FFu) ^ 0x200u) - 0x200);
}

/* i and q must already be within -512..511. */
static inline uint32_t dect_iq_pack(int16_t i, int16_t q)
{
    return (((uint32_t)i & 0x3FFu) << 10) | ((uint32_t)q & 0x3FFu);
}

/*
 * A capture is up to five runs of words in time order, like struct esp_sdr_rx_span. The caller owns
 * the words; callees only read them and keep no pointer after returning.
 * Valid: 1 <= segs <= 5, every words != NULL, every count >= 1, total <= DECT_CAPTURE_SAMPLES_MAX.
 * "Sample n" of a capture counts from 0 across the runs.
 */
#define DECT_CAPTURE_SEGS_MAX 5u
#define DECT_CAPTURE_SAMPLES_MAX 0x01000000u

typedef struct {
    const uint32_t *words;
    uint32_t count;
} dect_iq_seg_t;

typedef struct {
    dect_iq_seg_t seg[DECT_CAPTURE_SEGS_MAX];
    uint32_t segs;
} dect_capture_t;

#endif /* DECT_COMMON_H */
