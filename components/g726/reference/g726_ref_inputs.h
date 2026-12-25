/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Deterministic input signals shared by host/tests/g726_test.c and g726_ref_digests.c, so the
 * expected digests in the test can be regenerated with an independent codec. No codec code here.
 */
#ifndef G726_REF_INPUTS_H
#define G726_REF_INPUTS_H

#include <stddef.h>
#include <stdint.h>

#define G726_REF_SAMPLES 65536u
#define G726_REF_BLOCK 1024u /* the signal type changes every block */

static uint32_t g726_ref_next(uint32_t *x)
{
    *x ^= *x << 13;
    *x ^= *x >> 17;
    *x ^= *x << 5;
    return *x;
}

/* Noise at changing levels, square and triangle waves (short periods excite the tone detector),
 * full-scale steps, silence and DC extremes. */
static void g726_ref_pcm(int16_t out[G726_REF_SAMPLES])
{
    uint32_t x = 0x1234ABCDu;
    size_t i;
    for (i = 0; i < G726_REF_SAMPLES; i++) {
        uint32_t block = (uint32_t)(i / G726_REF_BLOCK);
        uint32_t r = g726_ref_next(&x);
        int32_t amp = (int32_t)(32767u >> ((block / 8u) % 8u));
        int32_t period = (int32_t)(2u + (block * 7u) % 23u);
        int32_t phase = (int32_t)(i % (size_t)period);
        int32_t v;
        switch (block % 8u) {
        case 0u: v = (int32_t)(r % (uint32_t)(2 * amp + 1)) - amp; break;
        case 1u: v = (phase < period / 2) ? amp : -amp; break;
        case 2u: v = -amp + (int32_t)((2 * (int64_t)amp * phase) / period); break;
        case 3u: v = 0; break;
        case 4u: v = (int32_t)(r % 9u) - 4; break;
        case 5u: v = ((block & 16u) != 0u) ? 32767 : -32768; break;
        case 6u: /* tone, then a sudden much louder burst: transition detector */
            v = ((i % G726_REF_BLOCK) < 768u) ? ((phase < period / 2) ? 400 : -400)
                                              : (int32_t)(r % 65536u) - 32768;
            break;
        default: v = ((i & 1u) != 0u) ? amp : -amp; break;
        }
        out[i] = (int16_t)v;
    }
}

/* mu-law octets: random, fixed patterns, square tones of changing period, and a quiet tone that
 * turns into loud noise (transition detector). Includes silence and negative zero. */
static void g726_ref_ulaw(uint8_t out[G726_REF_SAMPLES])
{
    static const uint8_t pattern[8] = {0x80u, 0x80u, 0x00u, 0x00u, 0xFFu, 0x7Fu, 0xA5u, 0x25u};
    uint32_t x = 0x9E3779B9u;
    size_t i;
    for (i = 0; i < G726_REF_SAMPLES; i++) {
        uint32_t block = (uint32_t)(i / G726_REF_BLOCK);
        uint32_t r = g726_ref_next(&x);
        uint32_t period = 2u + (block / 4u) % 7u;
        int high = (i % period) < period / 2u;
        switch (block % 4u) {
        case 0u: out[i] = (uint8_t)(r & 0xFFu); break;
        case 1u: out[i] = pattern[(i / (1u + block % 5u)) % 8u]; break;
        case 2u: out[i] = high ? 0x90u : 0x10u; break;
        default:
            out[i] = ((i % G726_REF_BLOCK) < 768u) ? (high ? 0xD0u : 0x50u) : (uint8_t)(r >> 8);
            break;
        }
    }
}

/* 4-bit codes, one per entry, including the all-zero code an encoder never sends. */
static void g726_ref_codes(uint8_t out[G726_REF_SAMPLES])
{
    uint32_t x = 0x0BADF00Du;
    size_t i;
    for (i = 0; i < G726_REF_SAMPLES; i++) {
        uint32_t block = (uint32_t)(i / G726_REF_BLOCK);
        uint32_t r = g726_ref_next(&x);
        switch (block % 3u) {
        case 0u: out[i] = (uint8_t)(r & 15u); break;
        case 1u: out[i] = (uint8_t)(((i & 1u) != 0u) ? 7u : 8u); break; /* largest steps */
        default: out[i] = (uint8_t)(((i % 64u) < 60u) ? ((i & 2u) != 0u ? 1u : 14u) : (r & 15u)); break;
        }
    }
}

#endif /* G726_REF_INPUTS_H */
