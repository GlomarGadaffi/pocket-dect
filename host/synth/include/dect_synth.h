/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Host-only DECT air generator: P32 packets with a correct A field and R-CRC, GFSK on the US
 * carriers, impairments, and 10-bit quantisation into the esp_sdr receive word. Frozen interface.
 * Implementation: host/synth/src. Written from ETSI EN 300 175-2 and -3, not from the receiver:
 * do not include or read dect_phy.h, dect_mac.h or their sources. May use double and libm.
 *
 * All times are absolute, in samples at 16 MS/s (ticks); a capture is a window onto that time line.
 */
#ifndef DECT_SYNTH_H
#define DECT_SYNTH_H

#include "dect_common.h"

/* Prolonged preamble 16 + S 32 + A 64 + B 320 + X 4 + Z 4. */
#define DECT_SYNTH_BITS_MAX 440u

typedef struct {
    double start_sample;    /* where symbol p0 begins; fractions allowed */
    double freq_offset_hz;  /* added to the nominal carrier */
    double clock_ppm;       /* symbol rate error, positive = faster */
    double amplitude;       /* carrier amplitude in ADC LSB; full scale is 511 */
    double phase_rad;       /* carrier phase at p0 */
    double fade_db;         /* level change, linear in dB, from first to last symbol */
    double echo_gain;       /* second path, relative amplitude; 0 = none */
    double echo_delay_samples;
    double echo_phase_rad;
    uint32_t seed;          /* fills the B and X fields with random bits */
    uint8_t carrier;        /* index 0..4 */
    uint8_t direction;      /* dect_dir_t */
    uint8_t header;         /* a0..a7 */
    uint8_t tail[5];        /* a8..a47, a8 = bit 7 of tail[0] */
    uint8_t corrupt_crc;    /* non-zero: send a wrong R-CRC */
    uint8_t prolonged_preamble; /* non-zero: 16 more preamble bits before p0 */
    uint8_t z_field;        /* non-zero: append the Z field */
} dect_synth_burst_t;

/* Channel and receiver impairments. All zero is a clean, noise-free channel. */
typedef struct {
    double noise_sigma;          /* standard deviation of I and of Q, LSB, white over 16 MHz */
    double dc_i;
    double dc_q;
    double iq_gain_imbalance_db; /* Q gain relative to I */
    double iq_phase_error_deg;
    uint32_t seed;               /* noise; the same seed and absolute sample give the same value */
    uint8_t swap_iq;             /* non-zero: exchange I and Q (inverts the spectrum) */
    uint8_t junk_high_bits;      /* non-zero: random bits in word bits 31:20 */
} dect_synth_channel_t;

/* The packet's bits, one per byte (0 or 1), in the order sent: prolonged preamble if set, then p0
 * onwards. DECT_E_FULL if capacity is too small (nothing written). */
dect_status_t dect_synth_bits(const dect_synth_burst_t *burst, uint8_t *bits, size_t capacity,
                              size_t *count);

/*
 * Render samples first_sample .. first_sample+count-1 into words. Packets are summed, then noise is
 * added, then the I/Q error, then DC (so dc_i and dc_q appear unaltered), then the I/Q swap, then
 * rounding and clipping to -512..511. Packets wholly or partly outside the window contribute what
 * falls inside. The transmitter is silent outside a packet apart
 * from a short ramp.
 * bursts may be NULL if burst_count is 0. DECT_E_ARG: NULL, count 0, a carrier or direction out of
 * range, or a negative amplitude.
 */
dect_status_t dect_synth_render(const dect_synth_channel_t *channel, const dect_synth_burst_t *bursts,
                                size_t burst_count, int64_t first_sample, uint32_t *words,
                                size_t count);

/*
 * noise_sigma that gives Eb/N0 = ebn0_db for a carrier of this amplitude, with
 * Eb = amplitude^2 * (16e6 / 1.152e6) and N0 = 2 * sigma^2 (per-sample units):
 * sigma = amplitude * sqrt((16 / 1.152) / (2 * 10^(ebn0_db / 10))).
 */
double dect_synth_noise_sigma(double amplitude, double ebn0_db);

/* Nominal start of full slot `slot` (0..23) of frame `frame`: (frame*24 + slot) * 160000 / 24.
 * Base packets normally use slots 0..11, the paired handset slot is slot + 12. */
double dect_synth_slot_start(uint32_t frame, uint32_t slot);

#endif /* DECT_SYNTH_H */
