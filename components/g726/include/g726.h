/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * ITU-T G.726 at 32 kbit/s and G.711 mu-law. Frozen interface.
 * Portable C11, integer arithmetic, no heap, no globals. Independent of the DECT modules.
 * One state per direction per call; not thread safe.
 *
 * Packing: two 4-bit codes per octet, the EARLIER sample in bits 7:4 (DECT order, EN 300 175-8
 * clause 5.1). RTP "G726-32" (RFC 3551) uses the opposite nibble order; swap at that boundary.
 */
#ifndef G726_H
#define G726_H

#include <stddef.h>
#include <stdint.h>

typedef enum {
    G726_OK = 0,
    G726_E_ARG = -1,   /* NULL pointer or an odd sample count */
    G726_E_SPACE = -2  /* output too small; nothing written, state unchanged */
} g726_status_t;

#define G726_STATE_BYTES 128u

typedef struct {
    uint64_t opaque[G726_STATE_BYTES / 8u];
} g726_state_t;

/* The reset state of the recommendation. */
g726_status_t g726_init(g726_state_t *state);

/* `samples` must be even; writes samples/2 octets. */
g726_status_t g726_encode_ulaw(g726_state_t *state, const uint8_t *ulaw, size_t samples,
                               uint8_t *code, size_t code_capacity);
/* Writes 2*code_octets samples, including the synchronous coding adjustment. */
g726_status_t g726_decode_ulaw(g726_state_t *state, const uint8_t *code, size_t code_octets,
                               uint8_t *ulaw, size_t ulaw_capacity);

/* The same with 16-bit linear PCM, full scale -32768..32767 (the codec works on the top 14 bits), as
 * G.726 Annex A: the linear decoder has no synchronous coding adjustment and limits its output to 14
 * bits. */
g726_status_t g726_encode_linear(g726_state_t *state, const int16_t *pcm, size_t samples,
                                 uint8_t *code, size_t code_capacity);
g726_status_t g726_decode_linear(g726_state_t *state, const uint8_t *code, size_t code_octets,
                                 int16_t *pcm, size_t pcm_capacity);

/* G.711 mu-law on the same 16-bit scale. A negative input is converted by its one's complement, as the
 * ITU-T Software Tool Library does. */
uint8_t g711_linear_to_ulaw(int16_t pcm);
int16_t g711_ulaw_to_linear(uint8_t ulaw);

#endif /* G726_H */
