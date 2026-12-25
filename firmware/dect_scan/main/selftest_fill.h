/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * The input of the `selftest` command: one stride holding the embedded packet, with low-level pseudo-random
 * noise everywhere else. The command's time figure stands for real captures, and dect_phy takes a shortcut on
 * exact zero samples, so silence would read fast. Portable C11, no state, so that the host test runs the same
 * words the board is timed on.
 */
#ifndef SELFTEST_FILL_H
#define SELFTEST_FILL_H

#include <stdint.h>
#include <string.h>

#include "dect_common.h"
#include "selftest_burst.h"

#define SELFTEST_NOISE 8 /* uniform -8..8 LSB per axis; the packet's amplitude is 100 */
#define SELFTEST_SEED 0x2545F491u

/* words holds count words; count >= DECT_SELFTEST_WORDS. */
static inline void selftest_fill(uint32_t *words, uint32_t count)
{
    const uint32_t span = 2u * SELFTEST_NOISE + 1u;
    uint32_t x = SELFTEST_SEED; /* xorshift32 */

    for (uint32_t n = 0u; n < count; n++) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        words[n] = dect_iq_pack((int16_t)((int32_t)((x >> 4) % span) - SELFTEST_NOISE),
                                (int16_t)((int32_t)((x >> 18) % span) - SELFTEST_NOISE));
    }
    /* the packet, from p0; the generator's words before it are silent */
    memcpy(&words[DECT_SELFTEST_P0], &dect_selftest_words[DECT_SELFTEST_P0],
           (DECT_SELFTEST_WORDS - DECT_SELFTEST_P0) * sizeof(uint32_t));
}

#endif /* SELFTEST_FILL_H */
