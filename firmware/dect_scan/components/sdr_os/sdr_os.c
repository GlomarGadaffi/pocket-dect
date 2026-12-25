/* SPDX-License-Identifier: GPL-3.0-or-later */
/* sdr_os.h on ESP-IDF 6.1.1. */
#include <stdlib.h>

#include "sdr_os.h"

#include "esp_err.h"
#include "esp_freertos_hooks.h"

/* sdkconfig.defaults can be overridden: check the settings the radio timing depends on. */
#if CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ != 240
#error "sdr_os: the radio timing assumes a 240 MHz CPU"
#endif
#if CONFIG_FREERTOS_HZ != 1000
#error "sdr_os: a 1 kHz tick is assumed"
#endif
#if !CONFIG_ESP_PHY_ENABLE_CERT_TEST || !CONFIG_ESP_PHY_DISABLE_PLL_TRACK
#error "sdr_os: CONFIG_ESP_PHY_ENABLE_CERT_TEST and CONFIG_ESP_PHY_DISABLE_PLL_TRACK are required"
#endif

/* Each core's counter wraps every 17.9 s; each core touches only its own entry, with interrupts masked. */
typedef struct {
    uint32_t last;
    uint32_t wraps;
} cycle_state_t;

static cycle_state_t s_cycles[portNUM_PROCESSORS];
static portMUX_TYPE s_mutex_create = portMUX_INITIALIZER_UNLOCKED;

IRAM_ATTR uint64_t sdr_cycles64(void)
{
    const sdr_irq_state_t irq = sdr_irq_mask();
    cycle_state_t *st = &s_cycles[esp_cpu_get_core_id()];
    const uint32_t now = sdr_cycles32();
    uint64_t value;

    if (now < st->last) {
        st->wraps++;
    }
    st->last = now;
    value = ((uint64_t)st->wraps << 32) | now;
    sdr_irq_restore(irq);
    return value;
}

static IRAM_ATTR void tick_hook(void)
{
    (void)sdr_cycles64();
}

esp_err_t sdr_os_init(void)
{
    for (UBaseType_t cpu = 0; cpu < portNUM_PROCESSORS; cpu++) {
        const esp_err_t err = esp_register_freertos_tick_hook_for_cpu(tick_hook, cpu);

        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}

void sdr_mutex_lock(sdr_mutex_t *mutex)
{
    portENTER_CRITICAL(&s_mutex_create);
    if (mutex->handle == NULL) {
        /* static creation allocates nothing and cannot block */
        mutex->handle = xSemaphoreCreateRecursiveMutexStatic(&mutex->storage);
    }
    portEXIT_CRITICAL(&s_mutex_create);
    /* The calls stay outside configASSERT: a build with assertions off drops its argument. A lock that cannot be
     * taken must not be run past. */
    if (mutex->handle == NULL || xSemaphoreTakeRecursive(mutex->handle, portMAX_DELAY) != pdTRUE) {
        abort();
    }
}

void sdr_mutex_unlock(sdr_mutex_t *mutex)
{
    if (xSemaphoreGiveRecursive(mutex->handle) != pdTRUE) {
        abort();
    }
}
