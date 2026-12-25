/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Widening a free-running 32-bit cycle counter to 64 bits. Portable C11, no state, so the host tests it.
 */
#ifndef SDR_CYCLES_H_
#define SDR_CYCLES_H_

#include <stdint.h>

#if defined(__GNUC__)
#define SDR_CYCLES_INLINE static inline __attribute__((always_inline)) /* callers run from IRAM */
#else
#define SDR_CYCLES_INLINE static inline
#endif

/*
 * total is the previous 64-bit value (0 at start), count the counter now. The low 32 bits of the result are
 * count, and the result is total plus the cycles that passed since. Right only if fewer than 2^32 cycles
 * passed, so it must be called at least that often (17.9 s at 240 MHz).
 */
SDR_CYCLES_INLINE uint64_t sdr_cycles_extend(uint64_t total, uint32_t count)
{
    return total + (uint32_t)(count - (uint32_t)total);
}

#endif /* SDR_CYCLES_H_ */
