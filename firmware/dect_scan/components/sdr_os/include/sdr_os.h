/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * The operating-system interface that the esp_sdr component calls, on ESP-IDF. Written for pocket-dect from the
 * names esp_sdr uses (docs/ARCHITECTURE.md section 8); it is not upstream's sdr_os, which is AGPL.
 * Only what the four esp_sdr sources need is here.
 */
#ifndef SDR_OS_H_
#define SDR_OS_H_

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "sdkconfig.h"

#include "esp_attr.h"
#include "esp_bit_defs.h"
#include "esp_cpu.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "xtensa/config/core.h"
#include "xtensa/xtruntime.h"

#ifndef ALWAYS_INLINE
#define ALWAYS_INLINE inline __attribute__((always_inline))
#endif
#define SDR_NOINLINE __attribute__((noinline))

#ifndef BIT
#define BIT(n) (1UL << (n))
#endif
/* Bits h down to l of a 32-bit word. */
#ifndef GENMASK
#define GENMASK(h, l) ((0xffffffffUL >> (31 - (h))) & (0xffffffffUL << (l)))
#endif
/* The field selected by mask, shifted down to bit 0, and the reverse. mask must not be 0. */
#ifndef FIELD_GET
#define FIELD_GET(mask, value) (((value) & (mask)) >> __builtin_ctzl(mask))
#endif
#ifndef FIELD_PREP
#define FIELD_PREP(mask, value) (((uint32_t)(value) << __builtin_ctzl(mask)) & (mask))
#endif
#ifndef MIN
#define MIN(a, b) (((a) < (b)) ? (a) : (b))
#endif
#ifndef MAX
#define MAX(a, b) (((a) > (b)) ? (a) : (b))
#endif
#ifndef ARRAY_SIZE
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#endif

#define SDR_LOGE(fmt, ...) ESP_LOGE("esp_sdr", fmt, ##__VA_ARGS__)
#define SDR_LOGI(fmt, ...) ESP_LOGI("esp_sdr", fmt, ##__VA_ARGS__)

/* Cycles: CCOUNT of the calling core at 240 MHz. Values from different cores must not be compared. */

#define SDR_CYCLES_PER_US 240u

static ALWAYS_INLINE uint32_t sdr_cycles32(void)
{
    return (uint32_t)esp_cpu_get_cycle_count();
}

/* 64-bit count for the calling core. IRAM. Needs sdr_os_init(). */
uint64_t sdr_cycles64(void);

static ALWAYS_INLINE uint32_t sdr_cycles_per_sec(void)
{
    return SDR_CYCLES_PER_US * 1000000u;
}

static ALWAYS_INLINE uint32_t sdr_us_to_cycles(uint32_t us)
{
    return us * SDR_CYCLES_PER_US;
}

static ALWAYS_INLINE uint32_t sdr_cycles_to_us(uint32_t cycles)
{
    return cycles / SDR_CYCLES_PER_US;
}

/* Spin until CCOUNT reaches target. Only esp_sdr's transmit file uses this; that code is never linked here, so
 * this is a plain loop without upstream's cycle-exact timing. */
static ALWAYS_INLINE void sdr_wait_cycle(uint32_t target)
{
    while ((int32_t)(sdr_cycles32() - target) < 0) {
    }
}

static ALWAYS_INLINE void sdr_busy_wait_us(uint32_t us)
{
    esp_rom_delay_us(us);
}

static inline int64_t sdr_uptime_ms(void)
{
    return esp_timer_get_time() / 1000;
}

/* A recursive lock with static storage; a zeroed object is valid and is created on first use. */
typedef struct {
    SemaphoreHandle_t handle;
    StaticSemaphore_t storage;
} sdr_mutex_t;

#define SDR_MUTEX_DEFINE(name) sdr_mutex_t name

void sdr_mutex_lock(sdr_mutex_t *mutex);
void sdr_mutex_unlock(sdr_mutex_t *mutex);

/* Mask interrupt levels up to XCHAL_EXCM_LEVEL on the calling core. */
typedef uint32_t sdr_irq_state_t;

static ALWAYS_INLINE sdr_irq_state_t sdr_irq_mask(void)
{
    return (sdr_irq_state_t)XTOS_SET_INTLEVEL(XCHAL_EXCM_LEVEL);
}

static ALWAYS_INLINE void sdr_irq_restore(sdr_irq_state_t state)
{
    XTOS_RESTORE_INTLEVEL(state);
}

/* Register the tick hooks that keep sdr_cycles64() going. Call once, before any other sdr_ function. */
esp_err_t sdr_os_init(void);

#endif /* SDR_OS_H_ */
