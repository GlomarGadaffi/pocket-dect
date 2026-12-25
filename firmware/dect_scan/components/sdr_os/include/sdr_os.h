/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * The operating-system interface that the esp_sdr component calls, on ESP-IDF. The names and signatures are
 * those the four esp_sdr sources need (docs/ARCHITECTURE.md section 8). NoModem's sdr_os, which declares the
 * same interface, is AGPL and is not linked.
 */
#ifndef SDR_OS_H_
#define SDR_OS_H_

#include <stdbool.h>
#include <stdint.h>

#include "sdkconfig.h"

#include "esp_attr.h"     /* IRAM_ATTR */
#include "esp_bit_defs.h" /* BIT */
#include "esp_cpu.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "xtensa/config/core.h"
#include "xtensa/xtruntime.h"

/* ---- helpers esp_sdr expects from this header ----------------------------------------------------------- */

#ifndef ALWAYS_INLINE
#define ALWAYS_INLINE __inline__ __attribute__((__always_inline__))
#endif
#define SDR_NOINLINE __attribute__((__noinline__))

#ifndef ARRAY_SIZE
#define ARRAY_SIZE(x) (sizeof(x) / sizeof((x)[0]))
#endif
#ifndef MIN
#define MIN(x, y) ((x) < (y) ? (x) : (y))
#endif
#ifndef MAX
#define MAX(x, y) ((x) > (y) ? (x) : (y))
#endif
/* A 32-bit word with bits high..low set. */
#ifndef GENMASK
#define GENMASK(high, low) ((UINT32_MAX >> (31u - (high))) & ~((UINT32_C(1) << (low)) - 1u))
#endif
/* Read and build the field a non-zero mask selects. */
#ifndef FIELD_GET
#define FIELD_GET(mask, word) (((uint32_t)(word) & (uint32_t)(mask)) >> __builtin_ctz(mask))
#endif
#ifndef FIELD_PREP
#define FIELD_PREP(mask, field) (((uint32_t)(field) << __builtin_ctz(mask)) & (uint32_t)(mask))
#endif

#define SDR_LOGE(...) ESP_LOGE("esp_sdr", __VA_ARGS__)
#define SDR_LOGI(...) ESP_LOGI("esp_sdr", __VA_ARGS__)

/* ---- time ------------------------------------------------------------------------------------------------ */

#define SDR_OS_CPU_MHZ 240u /* sdr_os.c refuses to build at another clock */

/* CCOUNT of the calling core. Values from different cores must not be compared. */
static ALWAYS_INLINE uint32_t sdr_cycles32(void)
{
    return (uint32_t)esp_cpu_get_cycle_count();
}

/* The same count, widened to 64 bits, per core. IRAM. Needs sdr_os_init(). */
uint64_t sdr_cycles64(void);

static ALWAYS_INLINE uint32_t sdr_us_to_cycles(uint32_t microseconds)
{
    return SDR_OS_CPU_MHZ * microseconds;
}

static ALWAYS_INLINE uint32_t sdr_cycles_to_us(uint32_t count)
{
    return count / SDR_OS_CPU_MHZ;
}

static ALWAYS_INLINE uint32_t sdr_cycles_per_sec(void)
{
    return sdr_us_to_cycles(UINT32_C(1000000));
}

/* Spin until CCOUNT has passed deadline (less than 2^31 cycles ahead). Only esp_sdr's transmit file calls this,
 * and that code is not linked, so it has no cycle-exact timing. */
static ALWAYS_INLINE void sdr_wait_cycle(uint32_t deadline)
{
    while ((int32_t)(deadline - sdr_cycles32()) > 0) {
    }
}

static ALWAYS_INLINE void sdr_busy_wait_us(uint32_t microseconds)
{
    esp_rom_delay_us(microseconds);
}

static ALWAYS_INLINE int64_t sdr_uptime_ms(void)
{
    return esp_timer_get_time() / INT64_C(1000);
}

/* ---- locks ------------------------------------------------------------------------------------------------ */

/* A recursive lock in static storage. A zeroed object is valid; the semaphore is made on first lock. */
typedef struct {
    StaticSemaphore_t memory;
    SemaphoreHandle_t semaphore;
} sdr_mutex_t;

#define SDR_MUTEX_DEFINE(name) sdr_mutex_t name

void sdr_mutex_lock(sdr_mutex_t *mutex);
void sdr_mutex_unlock(sdr_mutex_t *mutex);

/* Interrupt levels up to XCHAL_EXCM_LEVEL, on the calling core only. */
typedef uint32_t sdr_irq_state_t;

static ALWAYS_INLINE sdr_irq_state_t sdr_irq_mask(void)
{
    return (sdr_irq_state_t)XTOS_SET_INTLEVEL(XCHAL_EXCM_LEVEL);
}

static ALWAYS_INLINE void sdr_irq_restore(sdr_irq_state_t before)
{
    XTOS_RESTORE_INTLEVEL(before);
}

/* Register the tick hooks that keep sdr_cycles64() going. Call once, before any other sdr_ function. */
esp_err_t sdr_os_init(void);

#endif /* SDR_OS_H_ */
